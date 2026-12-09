# Cap'n Proto 1.6.1 security release

This advisory covers five security issues fixed for the Cap'n Proto 1.6.1
release. The issues affect separate APIs and have different impact and
mitigations.

All five vulnerabilities in this report were discovered internally by the
Cloudflare Security team using frontier cybersecurity AI models such as
Claude Mythos. All of these fixes have already been deployed to Cloudflare's
production servers.

This advisory comes one day after the 1.6.0 release. I (Kenton) apologize
that these patches were not included in 1.6.0. As we all know, security
patches have been coming fast and furious lately, and it can be hard to
keep track of everything. Immediately after releasing 1.6.0 yesterday, it was
pointed out to me that the Cloudflare Workers team was already floating several
additional patches that I hadn't been aware of. Obviously, these should have
been included in yesterday's release -- my mistake.

A CVE is required to identify a single vulnerability. Because this advisory
groups distinct issues into one release roll-up, no CVE is being requested for
it.

## WebSocket interleaved control-frame uninitialized memory disclosure

**Fixed in:**

- 1.x branch: `15b29e96679de4a14983b5eb25548d1f56ef9c3c`
- v2 branch: `63d960924895fcc90d0b418475241eec214ec756`
- release: 1.6.1

**Impact:** A remote WebSocket peer can disclose four bytes of uninitialized
heap memory per control frame, without limit, by interleaving an ordinary
uncompressed control frame (`Ping` or `Close`) inside a fragmented compressed
data message. Because KJ also did not enforce the RFC 6455 125-byte
control-frame payload limit, a peer could choose arbitrary allocation sizes up
to the configured message size limit to read the tail of freed heap blocks of
that size class.

**Mitigating factors:** Only applications that directly use KJ-HTTP WebSockets
with WebSocket compression (`permessage-deflate`) negotiated via
`HttpClientSettings::webSocketCompressionMode` or
`HttpServerSettings::webSocketCompressionMode` are affected. WebSocket
compression is disabled by default, and Cap'n Proto itself does not use or link
KJ-HTTP.

**Details:** This is a companion to the WebSocket RSV1 uninitialized memory
disclosure fixed in 1.6.0 (`2026-12-08-capnproto-v1.6.0-rollup.md`).

The 1.6.0 fix rejected the RSV1 (Per-Message Compressed) bit on control and
continuation frames. However, RFC 6455 permits control frames (`Ping`, `Pong`,
`Close`) to be interleaved between fragments of a fragmented data message. Such
control frames have `FIN = 1` and `RSV1 = 0`, so they passed the RSV1 check.

While a fragmented compressed data message is in progress, KJ tracks that state
in `fragmentCompressed`. When allocating the payload buffer for any frame with
`FIN = 1`, KJ checked `recvHeader.isCompressed() || fragmentCompressed` without
checking whether the frame was a data frame. For an interleaved control frame,
`fragmentCompressed` was true, so KJ allocated `payloadLen + 4` bytes to reserve
room for the `00 00 FF FF` deflate suffix required when decompressing a data
message. Because control frames are never decompressed, those four trailing
bytes remained uninitialized and were treated as part of the control frame's
payload:

- On a `Ping` frame, the four uninitialized bytes were echoed back to the peer
  in the `Pong` reply, and the peer could repeat this without limit while
  leaving the fragmented data message open.
- On a `Close` frame, the four uninitialized bytes were exposed through the
  close reason delivered to the application.

Additionally, KJ did not enforce RFC 6455 Section 5.5's 125-byte maximum payload
length for control frames, allowing a peer to select larger allocation size
classes up to `maxSize`. Either endpoint could attack the other. The issue does
not permit writing memory.

This issue affects releases 1.0.0 through 1.6.0 (since `fragmentCompressed` was
added in commit `5ab40b9f`).

The fix restricts the four-byte compression trailer allocation to data frames
(`isData && (recvHeader.isCompressed() || fragmentCompressed)`) and rejects any
control frame with a payload length greater than 125 bytes during header
validation with WebSocket protocol error 1002, before allocating payload
storage.

Applications that cannot update should leave WebSocket compression disabled when
communicating with untrusted peers.

## zlib `uInt` count truncation in KJ Gzip and WebSocket compression

**Fixed in:**

- 1.x branch: `96f526302cbfb75162fa914de5cc3f271c5dc74d`
- v2 branch: `d777d1aa14d63c4d7727414e037955fb79286081`
- release: 1.6.1

**Impact:** Passing a buffer larger than `UINT_MAX` (4 GiB - 1) to KJ's gzip
streams or compressed WebSocket processing truncates the length when assigning
to zlib's 32-bit `uInt` counters (`avail_in` and `avail_out`). On decompression
reads, KJ computes the number of produced bytes against the original `size_t`
buffer size rather than the truncated `uInt` passed to zlib, causing callers to
treat gigabytes of untouched buffer memory as valid decompressed output. On
writes and WebSocket compression, input bytes beyond the truncated count can be
silently omitted.

**Mitigating factors:** Requires passing a single contiguous `size_t` buffer
larger than `UINT_MAX` (~4 GiB) into KJ's gzip or WebSocket compression APIs.
Most applications process data in smaller chunks (including KJ's own
`readAllBytes()` and `pumpTo()`, which read in 4–8 KiB chunks) or enforce lower
memory and message size limits. Even when such a large buffer is allocated,
standard allocators typically satisfy allocations over 4 GiB directly from the
OS as zero-filled pages, so disclosing uninitialized heap data would generally
require reusing an existing multi-gigabyte buffer or a custom allocator that
returns dirty memory. 32-bit systems are unaffected because `size_t` cannot
exceed `UINT_MAX`. Cap'n Proto itself does not use or link KJ-Gzip or KJ-HTTP.

**Details:** KJ's stream interfaces accept `size_t` byte counts, while zlib's
`z_stream::avail_in` and `z_stream::avail_out` fields have type `uInt` (32 bits).

In `GzipInputStream::readImpl()`, `GzipAsyncInputStream::readImpl()`, and (on
the v2 branch) `GzipAsyncInputStream::tryReadSync()`, assigning `maxBytes` to
`ctx.avail_out` silently truncated it modulo 2^32. After `inflate()` returned,
KJ calculated the number of bytes produced as `maxBytes - ctx.avail_out` using
the untruncated `size_t` value. If a caller passed a buffer slightly larger than
4 GiB, zlib would write only a handful of bytes while KJ reported over 4 GiB
produced, exposing untouched memory in the output buffer to downstream code.

Similarly, `GzipOutputContext::setInput()`, `GzipOutputStream::write()`,
`GzipAsyncOutputStream::write()`, and WebSocket compression in
`ZlibContext::processMessage()` assigned `size_t` input sizes directly to
`ctx.avail_in`, silently dropping bytes when a single span exceeded `UINT_MAX`.

The gzip issue affects releases 0.7.0 through 1.6.0; the WebSocket compression
issue affects releases 1.0.0 through 1.6.0.

The fix clamps each `inflate()` call's output span to `uInt(kj::maxValue)` and
computes progress against that clamped span, splits synchronous and asynchronous
gzip writes and WebSocket compression inputs into chunks of at most
`uInt(kj::maxValue)` (with a `KJ_REQUIRE` guard in
`GzipOutputContext::setInput()`), and tracks WebSocket decompression's remaining
`maxSize` cumulatively across all chunks of a message rather than resetting the
limit per chunk.

Applications that cannot update should ensure individual read, write, and
WebSocket message buffers passed to KJ Gzip or KJ-HTTP never exceed `UINT_MAX`
bytes.

## Use-after-free in `ByteStream` `PathProber` when target is broken

**Fixed in:**

- 1.x branch: `497474b2be97fd8a15ddf5c3fb2b85ac370aa08c`
- v2 branch: `921ca6b737fe4e0e1e06f760e4e2ee2c84b8b7d9`
- release: 1.6.1

**Impact:** Pumping a KJ stream through `capnp::ByteStream` path shortening into
an already-broken `capnp::ByteStream::Client` capability triggers a synchronous
heap use-after-free, causing a crash or potential memory corruption.

**Mitigating factors:** Only applications that use `capnp::ByteStreamFactory`
(`capnp/compat/byte-stream.h`) to bridge KJ `AsyncOutputStream`s and Cap'n Proto
`ByteStream` RPC capabilities are affected. `capnp/compat/byte-stream` is an
optional add-on built only by the Bazel build (not autotools or CMake).

**Details:** `CapnpToKjStreamAdapter` uses an internal `PathProber` to detect
when a chain of KJ pipes and `ByteStream` capabilities can be shortened directly
to an underlying `ByteStream::Client`.

In `PathProber::pumpToShorterPath()`, the `PathProber` transfers ownership of
itself (`kj::Own<PathProber>`) into a `SubstreamCallbackImpl` server and
attaches that capability to an outgoing `target.getSubstreamRequest()` RPC. If
`target` is already a broken capability, `req.send()` immediately discards the
request and synchronously drops the `SubstreamCallbackImpl` capability,
destroying the `PathProber`—and the pump stored in `PathProber::task` that is
still active on the call stack—before `req.send()` returns. Immediately
afterward, `pumpToShorterPath()` dereferenced `readyFulfiller` on the freed
`PathProber` and returned through the freed pump state.

This issue affects releases 0.8.0 through 1.6.0.

The fix retains a local `ByteStream::SubstreamCallback::Client` reference across
`req.send()` and `readyFulfiller->fulfill()`, then defers releasing it to the
event loop via `kj::evalLater(...)`, ensuring the `PathProber` outlives the
synchronous call stack.

## Use-after-free in `AsyncPipe` blocked operation adapters

**Fixed in:**

- 1.x branch: `7fd177bc3e10c5f59b46b7fab48f3206a599c47c`
- v2 branch: `66b29258b92fdd0d5e06db7b4b965e01faadf64b`
- release: 1.6.1

**Impact:** If both endpoints of a KJ in-process `AsyncPipe`
(`kj::newOneWayPipe()` or `kj::newTwoWayPipe()`) are destroyed while an
in-flight read, write, or pump promise on the pipe is still alive, later
destroying or resuming that promise triggers a heap use-after-free (crash or
potential memory corruption).

**Mitigating factors:** KJ's `AsyncInputStream` and `AsyncOutputStream`
contracts already forbid destroying a stream while an operation promise started
on it is still alive, so callers that obey this contract are not affected. The
issue only manifests when application code violates that lifetime ordering—for
instance, during error teardown where both pipe endpoints are dropped before a
pending operation promise is canceled.

**Details:** `kj::newOneWayPipe()` and `kj::newTwoWayPipe()` share a
reference-counted `AsyncPipe` object between their read and write endpoints.
Previously, the promise adapters for blocked operations (`BlockedWrite`,
`BlockedPumpFrom`, `BlockedRead`, and `BlockedPumpTo`) and their retry
continuations stored only a raw reference (`AsyncPipe&`) to the pipe.

If both pipe endpoints were destroyed before a blocked operation promise was
dropped, the `AsyncPipe`'s reference count reached zero and the pipe was freed.
When the surviving promise was later destroyed or resumed, the adapter
destructor or continuation accessed the freed `AsyncPipe` (for example calling
`pipe.endState()`).

This issue affects releases 0.7.0 through 1.6.0.

The fix makes each blocked adapter and its retry continuations hold an owning
reference (`kj::Own<AsyncPipe>` on 1.x; `kj::Rc<AsyncPipe>` on v2) so the
underlying `AsyncPipe` remains alive until all in-flight operations have
completed or been canceled.

## Use-after-free in `AsyncTee::Branch` destruction with in-flight sink

**Fixed in:**

- 1.x branch: `a49fc3360479ba8f52ce03924b37b64a302f0119`
- v2 branch: `4848ba599bd3b34c5282fca9eb5215844ca90de6`
- release: 1.6.1

**Impact:** Destroying a branch of a KJ `AsyncTee` (`kj::newTee()` or
`AsyncInputStream::tryTee()`) while a read or pump promise on that branch is
still alive triggers a heap use-after-free (write-after-free) when that promise
later settles or is destroyed.

**Mitigating factors:** As with the `AsyncPipe` issue above, KJ's stream
contract already forbids destroying a stream while an operation on it is still
in flight, so compliant callers are not affected. Only applications using
`AsyncTee` that drop a tee branch before canceling its pending read or pump
promise are affected.

**Details:** Each `AsyncTee::Branch` and its active `ReadSink` or `PumpSink`
held mutual raw references: `Branch::sink` pointed to the active sink, and
`SinkBase::sinkLink` held a reference back to `Branch::sink`.

Previously, `Branch::~Branch()` checked `sink == nullptr` with a requirement
macro that broke out rather than terminating, removed the branch from the tee,
and freed the branch without detaching or rejecting the sink. When the surviving
read or pump promise was later settled or destroyed, `SinkBase::detach()` read
and wrote through its dangling reference to the freed `Branch::sink` field.

This issue affects releases 0.8.0 through 1.6.0.

The fix rejects any in-flight sink from `Branch::~Branch()` (which also detaches
it) and makes `SinkBase::sinkLink` nullable and cleared on detach, ensuring a
sink that outlives its branch never accesses the branch again.

## References

- [Cap'n Proto 1.6.0 security roll-up](https://github.com/capnproto/capnproto/blob/v2/security-advisories/2026-12-08-capnproto-v1.6.0-rollup.md)
- [Cap'n Proto 1.5.0 security roll-up](https://github.com/capnproto/capnproto/blob/v2/security-advisories/2026-07-09-capnproto-v1.5-rollup.md)
- [RFC 6455, The WebSocket Protocol](https://www.rfc-editor.org/rfc/rfc6455.html)
- [RFC 7692, Compression Extensions for WebSocket](https://www.rfc-editor.org/rfc/rfc7692.html)
