# Cap'n Proto 1.6.0 security release

This advisory covers three security issues fixed for the Cap'n Proto 1.6.0
release. The issues affect separate APIs and have different impact and
mitigations.

A CVE is required to identify a single vulnerability. Because this advisory
groups distinct issues into one release roll-up, no CVE is being requested for
it.

## SchemaLoader group scope validation bypass

**Fixed in:**

- 1.x branch: `3fb511f2bc6b490ae45dc7c6a46fc1fece5a2cc9`
- v2 branch: `a630c55a89ebea41279effa8597119472d16dcc9`
- release: 1.6.0

**Impact:** A malicious binary schema loaded through `SchemaLoader` can cause a
native out-of-bounds write when the application builds a message of that schema
with `DynamicStruct::Builder`, potentially leading to arbitrary code execution.

**Mitigating factors:** Only applications that accept untrusted binary schemas
and subsequently build messages using those schemas are affected. Accepting
schemas at runtime is unusual, though it is an explicitly supported
`SchemaLoader` use case.

**Details:** A group has no storage of its own. Instead, it is a view over the
storage of the struct that contains it. Its `scopeId` identifies its parent:
that containing struct, or, for a nested group, the group enclosing it.
`SchemaLoader` trusted a group's self-declared `scopeId` without checking it
against the struct that actually references the group as a field. So, a
malicious schema could declare a large group as belonging to one struct while
referencing it from a smaller struct. The loader checked the group's field
offsets against the larger declared scope, but a `DynamicStruct::Builder`
accessing the group through the smaller referencing struct applied the larger
group's layout to the smaller struct's storage, allowing a group field write to
land beyond the smaller struct's allocation.

Nested groups allowed the same write even when every `scopeId` was correct. The
loader grew a group's scope to be at least as large as the group, but only the
immediate scope. With a large group inside a small group inside a small struct,
the intermediate group grew while the top-level struct, which owns the storage,
did not.

Reading a message through `DynamicStruct::Reader` has additional bounds checks
and is not known to provide the same primitive.

The fix records, for every group field, which struct references the group. It
then rejects the referenced node unless it is a group whose `scopeId` identifies
that referencing struct, and rejects a second struct that references the same
group, whichever node is loaded first. The same check applies when a compiled-in
schema is loaded under an ID that a binary schema has already claimed. When a
group grows, the fix also propagates the new size up its scope chain to the
top-level struct.

Applications that cannot update should not pass schemas from untrusted sources
to `SchemaLoader`. Prefer schemas compiled from trusted sources at build time.

## WebSocket RSV1 uninitialized memory disclosure

**Fixed in:**

- 1.x branch: `d4a7e2728528140e48293fed4151ba5d75c28aba`
- v2 branch: `b31e88cd86f64382ee64abaf838b5a8f9dcf62c3`
- release: 1.6.0

**Impact:** A remote WebSocket peer can disclose four bytes of uninitialized
heap memory per frame by setting the RSV1 bit on a control or continuation
frame. For a `Ping`, the bytes are echoed back to the peer, without limit.

**Mitigating factors:** Only applications that directly use KJ-HTTP WebSockets
are affected. Cap'n Proto itself does not use or link KJ-HTTP. In releases
1.0.2 through 1.5.0, and on the v2 branch for every frame type except `Ping`,
WebSocket compression must also be enabled, through
`HttpClientSettings::webSocketCompressionMode` or
`HttpServerSettings::webSocketCompressionMode`; it is disabled by default.
Releases 1.0 through 1.0.1.1 are affected whether or not compression is enabled.

**Details:** KJ allocates a frame's payload buffer four bytes larger whenever
RSV1 (Per-Message Compressed) is set, to hold the `00 00 FF FF` suffix required
when decompressing a data message. Only the text and binary paths initialize
that suffix. RFC 7692 permits RSV1 only on the first frame of a data message,
but KJ did not enforce that before allocating the buffer, so on a control or
continuation frame the four trailing bytes stayed uninitialized and escaped:

- On a `Ping` frame, they are echoed directly back to the peer in the `Pong`
  reply, and the peer can repeat the request without limit.
- On a `Close` frame, they are exposed through the close code or reason
  delivered to the application.

The peer controlled the size of the allocation whose final four bytes were
disclosed, making this a useful primitive for reading the tail of recently
freed heap blocks of a chosen size class. KJ does not enforce the 125-byte
control-frame payload limit, so malformed frames could select larger sizes.
Either endpoint can attack the other. The issue does not permit writing memory.

The affected configurations vary by version:

- Releases 1.0, 1.0.1, and 1.0.1.1 are affected whether or not WebSocket
  compression is negotiated.
- Releases 1.0.2 through 1.5.0 are affected when the `permessage-deflate`
  extension is negotiated. Without compression, a later check rejects the
  malformed frame.
- On the v2 branch, a buffered `Ping` is handled before compression
  validation, so that path is affected whether or not compression is negotiated.
  This behavior has not appeared in an official release.

The fix rejects RSV1 on control and continuation frames during header
validation, before sizing or allocating the payload buffer, and closes the
connection with WebSocket status 1002.

For releases 1.0.2 through 1.5.0, applications that cannot update should leave
WebSocket compression disabled when communicating with untrusted peers. Other
affected versions have no workaround and must update.

## ListBuilder and ListReader offset inconsistency

**Fixed in:**

- 1.x branch: `7b67df790fa85298eb98eebec758f085051ee9f9`
- v2 branch: `756282d2316590a21fb6c2aaf632c3f530c69af2`
- release: 1.6.0

**Impact:** A maliciously-crafted message could trigger an out-of-bounds data
read (causing a crash or disclosing heap memory) if the application performed a
certain set of operations.

**Mitigating factors:** The application must perform a sequence of operations
that we expect is unusual:
1. Accept a message containing a list-of-pointers (e.g. `List(Text)`,
`List(Data)`, or `List(List(T))`; lists of primitives and lists of structs are
NOT impacted).
2. Copy that message into a `MessageBuilder`.
3. Obtain a `List<T>::Builder` for the specific field.
4. Call `asReader()` to convert the `List<T>::Builder` to `List<T>::Reader`.
5. Read an element of the list, or copy the `List<T>::Reader` into another
message.
6. To disclose memory rather than only crash, return the resulting data to an
attacker.

(Separately, obtaining an `AnyList::Builder` for such a field and casting it to
a pointer-list builder via `.as<List<T>>()` could also misinterpret the
struct's data section as a pointer; `AnyList::Builder` is rarely used.)

**Details:** Cap'n Proto's backwards-compatibility rules allow a
list-of-pointers to be upgraded to a list-of-structs, as long as the struct
type's `@0` field matches the list's original element type. For example, a
`List(Text)` can be upgraded to `List(NameId)` where `NameId` is defined as
`struct NameId { name @0 :Text; id @1 :UInt64; }`. To support such an upgrade,
binaries built before the upgrade which are expecting a list-of-pointers must
be prepared to receive a list-of-structs instead.

To implement this, the internal types `ListReader` and `ListBuilder` (which
underlie the public types `List<T>::Reader` and `List<T>::Builder`) are
designed to be aware that the offset between elements of the list may be
larger than the element size. For example, a `Text` pointer is 8 bytes, but
a `NameId` struct is 16 bytes. When a `List(NameId)` is being interpreted as
a `List(Text)` for backwards compatibility, the list reader must be aware that
the `Text` fields start 16 bytes apart rather than the typical 8.

Additionally, in a struct encoding, "primitive" (integer-typed) fields are
encoded in the "data section", while pointers go in the "pointer section". The
data section always comes first. Hence, when interpreting a `List(NameId)` as
a `List(Text)`, the first `Text` field is offset 8 bytes from the start of the
list (and in general, by the struct's data section size, which in a malicious
message can be up to 65,535 words, or ~512 KiB).

The problem is that `ListReader` and `ListBuilder` implemented this initial
offset in different ways. `ListReader` implemented it by storing a pointer to
the start of the list, and adding the data-section offset every time an element
was accessed. `ListBuilder` implemented it (in `getWritableListPointer()`) by
storing a pointer that had the initial offset baked in, so that the pointer
pointed at the first `Text` element and `ListBuilder::getPointerElement()` did
not add the offset.

When a `ListBuilder` was converted into a `ListReader` (e.g. by calling
`.asReader()` on it), the initial offset discrepancy was not accounted for: the
resulting `ListReader` inherited `ListBuilder`'s already-shifted pointer and
still added the data-section offset a second time on element access (and
treated the shifted pointer as the start of each struct when copying the list),
causing it to read past the end of the list and potentially past the end of the
segment. Additionally, `getWritableListPointerAnySize()` (used by
`AnyList::Builder`) left the pointer unshifted, so casting an
`AnyList::Builder` to a pointer-list builder caused
`ListBuilder::getPointerElement()` to read or overwrite the struct's data
section instead of its first pointer.

This bug was introduced in commit `25d34c67`, in November 2022, whith intended
to fix CVE-2022-46149 (see `2022-11-30-0-pointer-list-bounds.md`). The commit
changed the behavior of `ListReader` to fix the CVE, but failed to update
`ListBuilder` to match. Embarassingly, this simply moved the bug to a new place,
albeit one that is less likely to be exploitable in any given app.

The fix is to complete what `25d34c67` started, applying the same change to
`ListBuilder`.

## References

- [Cap'n Proto 1.5 security roll-up](https://github.com/capnproto/capnproto/blob/v2/security-advisories/2026-07-09-capnproto-v1.5-rollup.md)
- [Binary schema format](https://github.com/capnproto/capnproto/blob/v2/c++/src/capnp/schema.capnp)
- [SchemaLoader interface](https://github.com/capnproto/capnproto/blob/v2/c++/src/capnp/schema-loader.h)
- [RFC 7692, Compression Extensions for WebSocket](https://www.rfc-editor.org/rfc/rfc7692.html)
