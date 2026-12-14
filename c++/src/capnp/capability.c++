// Copyright (c) 2013-2014 Sandstorm Development Group, Inc. and contributors
// Licensed under the MIT License:
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.

#define CAPNP_PRIVATE

#include "capability.h"
#include "message.h"
#include "arena.h"
#include <kj/refcount.h>
#include <kj/debug.h>
#include <kj/list.h>
#include <kj/vector.h>
#include "generated-header-support.h"

#if !KJ_NO_RTTI
#include <typeinfo>
#endif

namespace capnp {

namespace _ {

void setGlobalBrokenCapFactoryForLayoutCpp(BrokenCapFactory& factory);
// Defined in layout.c++.

}  // namespace _

namespace {

static kj::Rc<ClientHook> newNullCap();

class BrokenCapFactoryImpl: public _::BrokenCapFactory {
public:
  kj::Rc<ClientHook> newBrokenCap(kj::StringPtr description) override {
    return capnp::newBrokenCap(description);
  }
  kj::Rc<ClientHook> newNullCap() override {
    return capnp::newNullCap();
  }
};

static BrokenCapFactoryImpl brokenCapFactory;

}  // namespace

ClientHook::ClientHook(const void* brand): brand(brand) {
  setGlobalBrokenCapFactoryForLayoutCpp(brokenCapFactory);
}

// =======================================================================================

Capability::Client::Client(decltype(nullptr))
    : hook(newNullCap()) {}

Capability::Client::Client(kj::Exception&& exception)
    : hook(newBrokenCap(kj::mv(exception))) {}

kj::Promise<kj::Maybe<int>> Capability::Client::getFd() {
  auto fd = hook->getFd();
  if (fd != kj::none) {
    return fd;
  } else KJ_IF_SOME(promise, hook->whenMoreResolved()) {
    return promise.attach(hook.addRef()).then([](kj::Rc<ClientHook> newHook) {
      return Client(kj::mv(newHook)).getFd();
    });
  } else {
    return kj::Maybe<int>(kj::none);
  }
}

kj::String Capability::Client::debugInfo() {
  kj::Vector<kj::ConstString> vec;
  hook->debugInfo(vec);
  return kj::strArray(vec, ":");
}

kj::Maybe<kj::Promise<Capability::Client>> Capability::Server::shortenPath() {
  return kj::none;
}

Capability::Server::DispatchCallResult Capability::Server::internalUnimplemented(
    const char* actualInterfaceName, uint64_t requestedTypeId) {
  return {
    KJ_EXCEPTION(UNIMPLEMENTED, "Requested interface not implemented.",
                 actualInterfaceName, requestedTypeId),
    false, true
  };
}

Capability::Server::DispatchCallResult Capability::Server::internalUnimplemented(
    const char* interfaceName, uint64_t typeId, uint16_t methodId) {
  return {
    KJ_EXCEPTION(UNIMPLEMENTED, "Method not implemented.", interfaceName, typeId, methodId),
    false, true
  };
}

kj::Promise<void> Capability::Server::internalUnimplemented(
    const char* interfaceName, const char* methodName, uint64_t typeId, uint16_t methodId) {
  return KJ_EXCEPTION(UNIMPLEMENTED, "Method not implemented.", interfaceName,
                      typeId, methodName, methodId);
}

ResponseHook::~ResponseHook() noexcept(false) {}

kj::Promise<void> ClientHook::whenResolved() {
  KJ_IF_SOME(promise, whenMoreResolved()) {
    return promise.then([](kj::Rc<ClientHook>&& resolution) {
      return resolution->whenResolved();
    });
  } else {
    return kj::READY_NOW;
  }
}

kj::Promise<void> Capability::Client::whenResolved() {
  return hook->whenResolved().attach(hook.addRef());
}

// =======================================================================================

static inline uint firstSegmentSize(kj::Maybe<MessageSize> sizeHint) {
  KJ_IF_SOME(s, sizeHint) {
    return s.wordCount;
  } else {
    return SUGGESTED_FIRST_SEGMENT_WORDS;
  }
}

class LocalResponse final: public ResponseHook {
public:
  LocalResponse(kj::Maybe<MessageSize> sizeHint)
      : message(firstSegmentSize(sizeHint)) {}

  MallocMessageBuilder message;
};

class LocalCallContext final: public CallContextHook, public ResponseHook {
public:
  LocalCallContext(kj::Own<MallocMessageBuilder>&& request, kj::Rc<ClientHook> clientRef,
                   ClientHook::CallHints hints, bool isStreaming)
      : request(kj::mv(request)), clientRef(kj::mv(clientRef)), hints(hints),
        isStreaming(isStreaming) {}

  AnyPointer::Reader getParams() override {
    KJ_IF_SOME(r, request) {
      return r.get()->getRoot<AnyPointer>();
    } else {
      KJ_FAIL_REQUIRE("Can't call getParams() after releaseParams().");
    }
  }
  void releaseParams() override {
    request = kj::none;
  }
  AnyPointer::Builder getResults(kj::Maybe<MessageSize> sizeHint) override {
    if (response == kj::none) {
      auto localResponse = kj::heap<LocalResponse>(sizeHint);
      responseBuilder = localResponse->message.getRoot<AnyPointer>();
      response = Response<AnyPointer>(responseBuilder.asReader(), kj::mv(localResponse));
    }
    return responseBuilder;
  }
  void setPipeline(kj::Rc<PipelineHook> pipeline) override {
    KJ_IF_SOME(f, tailCallPipelineFulfiller) {
      f->fulfill(AnyPointer::Pipeline(kj::mv(pipeline)));
    }
  }
  kj::Promise<void> tailCall(kj::Own<RequestHook>&& request) override {
    auto result = directTailCall(kj::mv(request));
    KJ_IF_SOME(f, tailCallPipelineFulfiller) {
      f->fulfill(AnyPointer::Pipeline(kj::mv(result.pipeline)));
    }
    return kj::mv(result.promise);
  }
  ClientHook::VoidPromiseAndPipeline directTailCall(kj::Own<RequestHook>&& request) override {
    KJ_REQUIRE(response == kj::none, "Can't call tailCall() after initializing the results struct.");

    if (hints.onlyPromisePipeline) {
      return {
        kj::NEVER_DONE,
        PipelineHook::from(request->sendForPipeline())
      };
    }

    if (isStreaming) {
      auto promise = request->sendStreaming();
      return { kj::mv(promise), kj::none };
    } else {
      auto promise = request->send();

      auto voidPromise = promise.then([this](Response<AnyPointer>&& tailResponse) {
        response = kj::mv(tailResponse);
      });

      return { kj::mv(voidPromise), PipelineHook::from(kj::mv(promise)) };
    }
  }
  kj::Promise<AnyPointer::Pipeline> onTailCall() override {
    auto paf = kj::newPromiseAndFulfiller<AnyPointer::Pipeline>();
    tailCallPipelineFulfiller = kj::mv(paf.fulfiller);
    return kj::mv(paf.promise);
  }

  kj::Maybe<kj::Own<MallocMessageBuilder>> request;
  kj::Maybe<Response<AnyPointer>> response;
  AnyPointer::Builder responseBuilder = nullptr;  // only valid if `response` is non-null
  kj::Rc<ClientHook> clientRef;
  kj::Maybe<kj::Own<kj::PromiseFulfiller<AnyPointer::Pipeline>>> tailCallPipelineFulfiller;
  ClientHook::CallHints hints;
  bool isStreaming;
};

class LocalRequest final: public RequestHook {
public:
  inline LocalRequest(uint64_t interfaceId, uint16_t methodId,
                      kj::Maybe<MessageSize> sizeHint, ClientHook::CallHints hints,
                      kj::Rc<ClientHook> client)
      : message(kj::heap<MallocMessageBuilder>(firstSegmentSize(sizeHint))),
        interfaceId(interfaceId), methodId(methodId), hints(hints), client(kj::mv(client)) {}

  RemotePromise<AnyPointer> send() override {
    bool isStreaming = false;
    return sendImpl(isStreaming);
  }

  kj::Promise<void> sendStreaming() override {
    // We don't do any special handling of streaming in RequestHook for local requests, because
    // there is no latency to compensate for between the client and server in this case.  However,
    // we record whether the call was streaming, so that it can be preserved as a streaming call
    // if the local capability later resolves to a remote capability.
    bool isStreaming = true;
    return sendImpl(isStreaming).ignoreResult();
  }

  AnyPointer::Pipeline sendForPipeline() override {
    KJ_REQUIRE(message.get() != nullptr, "Already called send() on this request.");

    hints.onlyPromisePipeline = true;
    bool isStreaming = false;
    auto context = kj::rc<LocalCallContext>(
        kj::mv(message), client.addRef(), hints, isStreaming);
    auto vpap = client->call(interfaceId, methodId, kj::mv(context), hints);
    return AnyPointer::Pipeline(kj::mv(vpap.pipeline));
  }

  kj::Own<MallocMessageBuilder> message;

private:
  uint64_t interfaceId;
  uint16_t methodId;
  ClientHook::CallHints hints;
  kj::Rc<ClientHook> client;

  RemotePromise<AnyPointer> sendImpl(bool isStreaming) {
    KJ_REQUIRE(message.get() != nullptr, "Already called send() on this request.");

    auto context = kj::rc<LocalCallContext>(kj::mv(message), client.addRef(), hints, isStreaming);
    auto promiseAndPipeline = client->call(interfaceId, methodId, context.addRef(), hints);

    // Now the other branch returns the response from the context.
    auto promise = promiseAndPipeline.promise.then([context=kj::mv(context)]() mutable {
      // force response allocation
      auto reader = context->getResults(MessageSize { 0, 0 }).asReader();

      if (context->isShared()) {
        // We can't just move away context->response as `context` itself is still referenced by
        // something -- probably a Pipeline object. As a bit of a hack, LocalCallContext itself
        // implements ResponseHook so that we can just return a ref on it.
        //
        // TODO(cleanup): Maybe ResponseHook should be refcounted? Note that context->response
        //   might not necessarily contain a LocalResponse if it was resolved by a tail call, so
        //   we'd have to add refcounting to all ResponseHook implementations.
        context->releaseParams();      // The call is done so params can definitely be dropped.
        context->clientRef = nullptr;  // Definitely not using the client cap anymore either.
        return Response<AnyPointer>(reader, context.toOwn());
      } else {
        return kj::mv(KJ_ASSERT_NONNULL(context->response));
      }
    });

    // We return the other branch.
    return RemotePromise<AnyPointer>(
        kj::mv(promise), AnyPointer::Pipeline(kj::mv(promiseAndPipeline.pipeline)));
  }
};

// =======================================================================================
// Call queues
//
// These classes handle pipelining in the case where calls need to be queued in-memory until some
// local operation completes.

static kj::Exception noPipelineException() {
  return KJ_EXCEPTION(FAILED,
      "caller specified noPromisePipelining hint, but then tried to pipeline");
}

struct PipelinedClients: public kj::Refcounted {
  // Tracks the QueuedClients created from a queued call's QueuedPipeline so QueuedClient::resolve()
  // can await their resolution before forwarding the next queued call — even if the caller dropped
  // the QueuedPipeline immediately after calling getPipelinedCap().
  kj::Vector<kj::WeakRc<ClientHook>> clients;
};

class QueuedPipeline final: public PipelineHook {
  // A PipelineHook which simply queues calls while waiting for a PipelineHook to which to forward
  // them.

public:
  QueuedPipeline(kj::Promise<kj::Maybe<kj::Rc<PipelineHook>>>&& promiseParam,
                 kj::Maybe<kj::Rc<PipelinedClients>> pipelinedClients)
      : promise(promiseParam.fork()),
        selfResolutionOp(promise.addBranch().then(
            [this](kj::Maybe<kj::Rc<PipelineHook>> inner) {
          KJ_IF_SOME(i, inner) {
            redirect = kj::mv(i);
          } else {
            redirect = newBrokenPipeline(noPipelineException());
          }
        }, [this](kj::Exception&& exception) {
          redirect = newBrokenPipeline(kj::mv(exception));
        }).eagerlyEvaluate(nullptr)),
        pipelinedClients(kj::mv(pipelinedClients)) {}

  kj::Rc<ClientHook> getPipelinedCap(kj::ArrayPtr<const PipelineOp> ops) override {
    auto copy = kj::heapArrayBuilder<PipelineOp>(ops.size());
    for (auto& op: ops) {
      copy.add(op);
    }
    return getPipelinedCap(copy.finish());
  }

  kj::Rc<ClientHook> getPipelinedCap(kj::Array<PipelineOp>&& ops) override;

private:
  kj::ForkedPromise<kj::Maybe<kj::Rc<PipelineHook>>> promise;

  kj::Maybe<kj::Rc<PipelineHook>> redirect;
  // Once the promise resolves, this will become non-null and point to the underlying object.

  kj::Promise<void> selfResolutionOp;
  // Represents the operation which will set `redirect` when possible.

  kj::Maybe<kj::Rc<PipelinedClients>> pipelinedClients;
  // Shared with the originating QueuedCall, if any, so it can await resolution of any pipelined
  // capabilities created from this pipeline.

  kj::HashMap<kj::Array<PipelineOp>, kj::Rc<ClientHook>> clientMap;
  // If the same pipelined cap is requested twice, we have to return the same object. This is
  // necessary because each ClientHook we create is a QueuedClient which queues up calls. If we
  // return a new one each time, there will be several queues, and ordering of calls will be lost
  // between the queues.
  //
  // One case where this is particularly problematic is with promises resolved over RPC. Consider
  // this case:
  //
  // * Alice holds a promise capability P pointing towards Bob.
  // * Bob makes a call Q on an object hosted by Alice.
  // * Without waiting for Q to complete, Bob obtains a pipelined-promise capability for Q's
  //   eventual result, P2.
  // * Alice invokes a method M on P. The call is sent to Bob.
  // * Bob resolves Alice's original promise P to P2.
  // * Alice receives a Resolve message from Bob resolving P to Q's eventual result.
  //   * As a result, Alice calls getPipelinedCap() on the QueuedPipeline for Q's result, which
  //     returns a QueuedClient for that result, which we'll call QR1.
  //   * Alice also sends a Disembargo to Bob.
  // * Alice calls a method M2 on P. This call is blocked locally waiting for the disembargo to
  //   complete.
  // * Bob receives Alice's first method call, M. Since it's addressed to P, which later resolved
  //   to Q's result, Bob reflects the call back to Alice.
  // * Alice receives the reflected call, which is addressed to Q's result.
  //   * Alice calls getPipelinedCap() on the QueuedPipeline for Q's result, which returns a
  //     QueuedClient for that result, which we'll call QR2.
  //   * Alice enqueues the call M on QR2.
  // * Bob receives Alice's Disembargo message, and reflects it back.
  // * Alices receives the Disembrago.
  //   * Alice unblocks the method cgall M2, which had been blocked on the embargo.
  //   * The call M2 is then equeued onto QR1.
  // * Finally, the call Q completes.
  //   * This causes QR1 and QR2 to resolve to their final destinations. But if QR1 and QR2 are
  //     separate objects, then one of them must resolve first. QR1 was created first, so naturally
  //     it resolves first, followed by QR2.
  //   * Because QR1 resolves first, method call M2 is delivered first.
  //   * QR2 resolves second, so method call M1 is delivered next.
  //   * THIS IS THE WRONG ORDER!
  //
  // In order to avoid this problem, it's necessary for QR1 and QR2 to be the same object, so that
  // they share the same call queue. In this case, M2 is correctly enqueued onto QR2 *after* M1 was
  // enqueued on QR1, and so the method calls are delivered in the correct order.
};

class QueuedClient final: public ClientHook {
  // A ClientHook which simply queues calls while waiting for a ClientHook to which to forward
  // them.

public:
  QueuedClient(kj::Promise<kj::Rc<ClientHook>>&& promiseParam)
      : promise(promiseParam.fork()),
        resolveOp(promise.addBranch().then([this](kj::Rc<ClientHook>&& inner) {
          return resolve(kj::mv(inner));
        }, [this](kj::Exception&& exception) {
          return resolve(newBrokenCap(kj::mv(exception)));
        }).eagerlyEvaluate(nullptr)) {}

  Request<AnyPointer, AnyPointer> newCall(
      uint64_t interfaceId, uint16_t methodId, kj::Maybe<MessageSize> sizeHint,
      CallHints hints) override {
    KJ_IF_SOME(r, redirect) {
      // Like call(), new calls go directly to the resolution once we have one.
      return r->newCall(interfaceId, methodId, sizeHint, hints);
    }

    auto hook = kj::heap<LocalRequest>(
        interfaceId, methodId, sizeHint, hints, addRefToThis());
    auto root = hook->message->getRoot<AnyPointer>();
    return Request<AnyPointer, AnyPointer>(root, kj::mv(hook));
  }

  VoidPromiseAndPipeline call(uint64_t interfaceId, uint16_t methodId,
                              kj::Rc<CallContextHook> context, CallHints hints) override {
    KJ_IF_SOME(r, redirect) {
      // `redirect` is set only after every queued call has been forwarded, so no earlier call
      // can still be waiting. Forwarding right away keeps this call in order with calls that
      // callers make directly on getResolved().
      return r->call(interfaceId, methodId, kj::mv(context), hints);
    }

    auto pipelinedClients = hints.noPromisePipelining
        ? kj::Maybe<kj::Rc<PipelinedClients>>(kj::none)
        : kj::Maybe<kj::Rc<PipelinedClients>>(kj::rc<PipelinedClients>());

    auto promise = kj::newAdaptedPromise<CallResult, QueuedCall>(
        *this, interfaceId, methodId, kj::mv(context), hints,
        pipelinedClients.map([](kj::Rc<PipelinedClients>& p) { return p.addRef(); }));

    if (hints.noPromisePipelining) {
      // Optimize for no pipelining.
      return VoidPromiseAndPipeline {
        promise.then([](CallResult&& result) { return kj::mv(result.completion); }),
        kj::none
      };
    } else if (hints.onlyPromisePipeline) {
      auto pipelinePromise = promise.then([](CallResult&& result) {
        return kj::mv(result.pipeline);
      });
      return VoidPromiseAndPipeline {
        kj::NEVER_DONE,
        kj::rc<QueuedPipeline>(kj::mv(pipelinePromise), kj::mv(pipelinedClients))
      };
    } else {
      auto split = promise.then([](CallResult&& result) {
        return kj::tuple(kj::mv(result.completion), kj::mv(result.pipeline));
      }).split();

      kj::Promise<void> completionPromise = kj::mv(kj::get<0>(split));
      kj::Promise<kj::Maybe<kj::Rc<PipelineHook>>> pipelinePromise = kj::mv(kj::get<1>(split));

      auto pipeline = kj::rc<QueuedPipeline>(kj::mv(pipelinePromise), kj::mv(pipelinedClients));

      // OK, now we can actually return our thing.
      return VoidPromiseAndPipeline { kj::mv(completionPromise), kj::mv(pipeline) };
    }
  }

  kj::Maybe<ClientHook&> getResolved() override {
    KJ_IF_SOME(inner, redirect) {
      return *inner;
    } else {
      return kj::none;
    }
  }

  kj::Maybe<kj::Promise<kj::Rc<ClientHook>>> whenMoreResolved() override {
    return promise.addBranch();
  }

  kj::Maybe<int> getFd() override {
    KJ_IF_SOME(r, redirect) {
      return r->getFd();
    } else {
      return kj::none;
    }
  }

  void debugInfo(kj::Vector<kj::ConstString>& chain) override {
    KJ_IF_SOME(r, redirect) {
      chain.add("resolved"_kjc);
      r->debugInfo(chain);
    } else {
      chain.add("promise"_kjc);
    }
  }

private:
  typedef kj::ForkedPromise<kj::Rc<ClientHook>> ClientHookPromiseFork;

  struct CallResult {
    // What a queued call produces once resolve() forwards it.

    kj::Promise<void> completion;
    kj::Maybe<kj::Rc<PipelineHook>> pipeline;
  };

  class QueuedCall {
    // Adapter for a call that waits in `queue` until resolve() forwards it.

  public:
    QueuedCall(kj::PromiseFulfiller<CallResult>& fulfiller, QueuedClient& queuedClient,
               uint64_t interfaceId, uint16_t methodId, kj::Rc<CallContextHook> context,
               CallHints hints, kj::Maybe<kj::Rc<PipelinedClients>> pipelinedClients)
        : fulfiller(fulfiller), client(queuedClient.addRefToThis()), interfaceId(interfaceId),
          methodId(methodId), context(kj::mv(context)), hints(hints),
          pipelinedClients(kj::mv(pipelinedClients)) {
      client->queue.add(*this);
    }
    ~QueuedCall() noexcept(false) {
      if (link.isLinked()) {
        client->queue.remove(*this);
      }
    }
    KJ_DISALLOW_COPY_AND_MOVE(QueuedCall);

    kj::Maybe<kj::Promise<void>> forward(ClientHook& target, bool waitForPipelined) {
      // The caller has already removed this call from the queue.
      fulfiller.rejectIfThrows([&]() {
        auto vpap = target.call(interfaceId, methodId, kj::mv(context), hints);
        fulfiller.fulfill({ kj::mv(vpap.promise), kj::mv(vpap.pipeline) });
      });

      if (!waitForPipelined) return kj::none;
      KJ_IF_SOME(p, pipelinedClients) {
        if (p->clients.empty()) return kj::none;
        kj::Vector<kj::Promise<void>> waits;
        for (auto& weak: p->clients) {
          KJ_IF_SOME(c, weak) {
            KJ_IF_SOME(more, c->whenMoreResolved()) {
              waits.add(more.then(
                  [](kj::Rc<ClientHook>&&) {}, [](kj::Exception&&) {}).attach(kj::mv(c)));
            }
          }
        }
        if (waits.empty()) return kj::none;
        if (waits.size() == 1) return kj::mv(waits[0]);
        return kj::joinPromises(waits.releaseAsArray());
      }
      return kj::none;
    }

    kj::ListLink<QueuedCall> link;

  private:
    kj::PromiseFulfiller<CallResult>& fulfiller;

    kj::Rc<QueuedClient> client;
    // A queued call still goes through if the caller drops the client, as it would have had the
    // client already resolved.

    uint64_t interfaceId;
    uint16_t methodId;
    kj::Rc<CallContextHook> context;
    CallHints hints;
    kj::Maybe<kj::Rc<PipelinedClients>> pipelinedClients;
  };

  kj::Promise<void> forwardQueue(kj::Rc<ClientHook> inner) {
    // Forward queued calls in order, awaiting resolution of any pipelined capabilities produced by
    // a call before forwarding the next call. Because `resolveOp` is the first branch of `promise`
    // and each awaited `whenMoreResolved()` resolves depth-first, `queue` drains and `redirect` is
    // set before any `whenMoreResolved()` branch on this client runs, and before any queued call
    // can return via `evalLater()`.
    while (!queue.empty()) {
      auto& call = queue.front();
      queue.remove(call);
      KJ_IF_SOME(wait, call.forward(*inner, !queue.empty())) {
        co_await kj::mv(wait);
      }
    }
    redirect = kj::mv(inner);
  }

  kj::Promise<void> resolve(kj::Rc<ClientHook> inner) {
    if (queue.empty()) {
      redirect = kj::mv(inner);
      return kj::READY_NOW;
    }
    return forwardQueue(kj::mv(inner));
  }

  kj::Maybe<kj::Rc<ClientHook>> redirect;
  // Once the promise resolves and every queued call has been forwarded, this will become non-null
  // and point to the underlying object.

  kj::List<QueuedCall, &QueuedCall::link> queue;
  // Calls waiting for the promise to resolve, in the order they were made. Each one holds a
  // reference to this client, so the queue is empty whenever the client is destroyed.

  ClientHookPromiseFork promise;
  // Resolves to the ClientHook we forward to. `resolveOp` is always its first branch, so every
  // `whenMoreResolved()` branch runs after `resolveOp` drains `queue` and sets `redirect`, and
  // before any queued call returns (which involves at least an `evalLater()`).

  kj::Promise<void> resolveOp;
};

kj::Rc<ClientHook> QueuedPipeline::getPipelinedCap(kj::Array<PipelineOp>&& ops) {
  KJ_IF_SOME(r, redirect) {
    return r->getPipelinedCap(kj::mv(ops));
  } else {
    return clientMap.findOrCreate(ops.asPtr(), [&]() {
      auto clientPromise = promise.addBranch()
          .then([ops = KJ_MAP(op, ops) { return op; }](
              kj::Maybe<kj::Rc<PipelineHook>> pipeline) {
        KJ_IF_SOME(p, pipeline) {
          return p->getPipelinedCap(kj::mv(ops));
        } else {
          return newBrokenCap(noPipelineException());
        }
      });
      auto client = kj::rc<QueuedClient>(kj::mv(clientPromise));
      KJ_IF_SOME(p, pipelinedClients) {
        p->clients.add(client.downgrade());
      }
      return kj::HashMap<kj::Array<PipelineOp>, kj::Rc<ClientHook>>::Entry {
        kj::mv(ops), kj::mv(client)
      };
    }).addRef();
  }
}

// =======================================================================================

class LocalPipeline final: public PipelineHook {
public:
  inline LocalPipeline(kj::Rc<CallContextHook> contextParam)
      : context(kj::mv(contextParam)),
        results(context->getResults(MessageSize { 0, 0 })) {}

  kj::Rc<ClientHook> getPipelinedCap(kj::ArrayPtr<const PipelineOp> ops) override {
    return results.getPipelinedCap(ops);
  }

private:
  kj::Rc<CallContextHook> context;
  AnyPointer::Reader results;
};

class LocalClient final: public ClientHook {
public:
  LocalClient(kj::Own<Capability::Server>&& serverParam, bool revocable = false)
      : ClientHook(&BRAND) {
    auto& serverRef = *server.emplace(kj::mv(serverParam));
    serverRef.thisHook = this;
    if (revocable) revoker.emplace();
    startResolveTask(serverRef);
  }
  LocalClient(kj::Own<Capability::Server>&& serverParam,
              _::CapabilityServerSetBase& capServerSet, void* ptr,
              bool revocable = false)
      : ClientHook(&BRAND), capServerSet(&capServerSet), ptr(ptr) {
    auto& serverRef = *server.emplace(kj::mv(serverParam));
    serverRef.thisHook = this;
    if (revocable) revoker.emplace();
    startResolveTask(serverRef);
  }

  ~LocalClient() noexcept(false) {
    KJ_IF_SOME(s, server) {
      s->thisHook = kj::none;
    }
    KJ_IF_SOME(link, embargoLink) {
      link->client = kj::none;
    }
  }

  bool isRevocable() {
    return revoker != kj::none;
  }

  void revoke(kj::Exception&& e) {
    KJ_IF_SOME(s, server) {
      KJ_ASSERT_NONNULL(revoker).cancel(e);
      brokenException = kj::mv(e);
      s->thisHook = kj::none;
      server = kj::none;
    }
  }

  Request<AnyPointer, AnyPointer> newCall(
      uint64_t interfaceId, uint16_t methodId, kj::Maybe<MessageSize> sizeHint,
      CallHints hints) override {
    KJ_IF_SOME(r, resolved) {
      // We resolved to a shortened path. New calls MUST go directly to the replacement capability
      // so that their ordering is consistent with callers who call getResolved() to get direct
      // access to the new capability. In particular it's important that we don't place these calls
      // in our streaming queue.
      return r->newCall(interfaceId, methodId, sizeHint, hints);
    }

    auto hook = kj::heap<LocalRequest>(
        interfaceId, methodId, sizeHint, hints, addRefToThis());
    auto root = hook->message->getRoot<AnyPointer>();
    return Request<AnyPointer, AnyPointer>(root, kj::mv(hook));
  }

  VoidPromiseAndPipeline call(uint64_t interfaceId, uint16_t methodId,
                              kj::Rc<CallContextHook> context, CallHints hints) override {
    KJ_IF_SOME(r, resolved) {
      // We resolved to a shortened path. New calls MUST go directly to the replacement capability
      // so that their ordering is consistent with callers who call getResolved() to get direct
      // access to the new capability. In particular it's important that we don't place these calls
      // in our streaming queue.
      return r->call(interfaceId, methodId, kj::mv(context), hints);
    }

    auto contextPtr = context.get();

    // We don't want to actually dispatch the call synchronously, because we don't want the callee
    // to have any side effects before the promise is returned to the caller.  This helps avoid
    // race conditions.
    //
    // So, we do an evalLater() here.
    //
    // Note also that QueuedClient depends on this evalLater() to ensure that pipelined calls don't
    // complete before 'whenMoreResolved()' promises resolve.
    auto promise = kj::evalLater(
        [this,interfaceId,methodId,contextPtr,pending=PendingCall(*this)]() mutable {
      pending.dispatched();
      if (blocked) {
        return kj::newAdaptedPromise<kj::Promise<void>, BlockedCall>(
            *this, interfaceId, methodId, *contextPtr);
      } else {
        return callInternal(interfaceId, methodId, *contextPtr);
      }
    }).attach(addRefToThis());

    if (hints.noPromisePipelining) {
      // No need to set up pipelining..

      // Make sure we release the params on return, since we would on the normal pipelining path.
      // TODO(perf): Experiment with whether this is actually useful. It seems likely the params
      //   will be released soon anyway, so maybe this is a waste?
      promise = promise.then([context=kj::mv(context)]() mutable {
        context->releaseParams();
      });

      // When we do apply pipelining, the use of `.fork()` has the side effect of eagerly
      // evaluating the promise. To match the behavior here, we use `.eagerlyEvaluate()`.
      // TODO(perf): Maybe we don't need to match behavior? It did break some tests but arguably
      //   those tests are weird and not what a real program would do...
      promise = promise.eagerlyEvaluate(nullptr);
      return VoidPromiseAndPipeline { kj::mv(promise), kj::none };
    }

    kj::Promise<void> completionPromise = nullptr;
    kj::Promise<void> pipelineBranch = nullptr;

    if (hints.onlyPromisePipeline) {
      pipelineBranch = kj::mv(promise);
      completionPromise = kj::NEVER_DONE;
    } else {
      // We have to fork this promise for the pipeline to receive a copy of the answer.
      auto forked = promise.fork();
      pipelineBranch = forked.addBranch();
      completionPromise = forked.addBranch().attach(context.addRef());
    }

    auto pipelinePromise = pipelineBranch
        .then([context=context.addRef()]() mutable -> kj::Maybe<kj::Rc<PipelineHook>> {
          context->releaseParams();
          return kj::rc<LocalPipeline>(kj::mv(context));
        });

    auto tailCallPromise = context->onTailCall();
    auto tailPipelinePromise = tailCallPromise
        .then([context = kj::mv(context)](AnyPointer::Pipeline&& pipeline) {
      return PipelineHook::from(kj::mv(pipeline));
    });

    pipelinePromise = pipelinePromise.exclusiveJoin(kj::mv(tailPipelinePromise));

    return VoidPromiseAndPipeline { kj::mv(completionPromise),
        kj::rc<QueuedPipeline>(kj::mv(pipelinePromise), kj::none) };
  }

  kj::Maybe<ClientHook&> getResolved() override {
    return resolved.map([](kj::Rc<ClientHook>& hook) -> ClientHook& { return *hook; });
  }

  kj::Maybe<kj::Promise<kj::Rc<ClientHook>>> whenMoreResolved() override {
    KJ_IF_SOME(r, resolved) {
      return kj::Promise<kj::Rc<ClientHook>>(r.addRef());
    } else KJ_IF_SOME(t, resolveTask) {
      return t.addBranch().then([this]() {
        return KJ_ASSERT_NONNULL(resolved).addRef();
      });
    } else {
      return kj::none;
    }
  }

  static const uint BRAND;
  // Value is irrelevant; used for pointer.

  kj::Maybe<kj::Promise<void*>> getLocalServer(_::CapabilityServerSetBase& capServerSet) {
    // If this is a local capability created through `capServerSet`, return the underlying Server.
    // Otherwise, return nullptr. Default implementation (which everyone except LocalClient should
    // use) always returns nullptr.

    if (this->capServerSet == &capServerSet) {
      if (blocked) {
        // If streaming calls are in-flight, it could be the case that they were originally sent
        // over RPC and reflected back, before the capability had resolved to a local object. In
        // that case, the client may already perceive these calls as "done" because the RPC
        // implementation caused the client promise to resolve early. However, the capability is
        // now local, and the app is trying to break through the LocalClient wrapper and access
        // the server directly, bypassing the stream queue. Since the app thinks that all
        // previous calls already completed, it may then try to queue a new call directly on the
        // server, jumping the queue.
        //
        // We can solve this by delaying getLocalServer() until all current streaming calls have
        // finished. Note that if a new streaming call is started *after* this point, we need not
        // worry about that, because in this case it is presumably a local call and the caller
        // won't be informed of completion until the call actually does complete. Thus the caller
        // is well-aware that this call is still in-flight.
        //
        // However, the app still cannot assume that there aren't multiple clients, perhaps even
        // a malicious client that tries to send stream requests that overlap with the app's
        // direct use of the server... so it's up to the app to check for and guard against
        // concurrent calls after using getLocalServer().
        return kj::newAdaptedPromise<kj::Promise<void>, BlockedCall>(*this)
            .then([this]() { return ptr; });
      } else {
        return kj::Promise<void*>(ptr);
      }
    } else {
      return kj::none;
    }
  }

  void* tryGetLocalServerSync(_::CapabilityServerSetBase& capServerSet) {
    if (this->capServerSet == &capServerSet && !blocked) {
      return ptr;
    } else {
      return nullptr;
    }
  }

  kj::Maybe<int> getFd() override {
    KJ_IF_SOME(s, server) {
      return s->getFd();
    } else {
      return kj::none;
    }
  }

  void debugInfo(kj::Vector<kj::ConstString>& chain) override {
    KJ_IF_SOME(e, brokenException) {
      chain.add("broken"_kjc);
      chain.add(kj::str(e));
    } else KJ_IF_SOME(r, resolved) {
      chain.add("shortened"_kjc);
      r->debugInfo(chain);
    } else KJ_IF_SOME(s, server) {
      chain.add("local"_kjc);
#if !KJ_NO_RTTI
      auto& ref = *s;
      chain.add(kj::str(typeid(ref).name()));
#endif
    } else {
      chain.add("revoked"_kjc);
    }
  }

private:
  kj::Maybe<kj::Own<Capability::Server>> server;
  _::CapabilityServerSetBase* capServerSet = nullptr;
  void* ptr = nullptr;

  kj::Maybe<kj::ForkedPromise<void>> resolveTask;
  kj::Maybe<kj::Rc<ClientHook>> resolved;

  kj::Maybe<kj::Canceler> revoker;
  // If non-null, all promises must be wrapped in this revoker.

  void startResolveTask(Capability::Server& serverRef) {
    resolveTask = serverRef.shortenPath().map([this](kj::Promise<Capability::Client> promise) {
      KJ_IF_SOME(r, revoker) {
        promise = r.wrap(kj::mv(promise));
      }

      return promise.then([this](Capability::Client&& cap) {
        auto hook = ClientHook::from(kj::mv(cap));

        if (blocked || pendingCalls > 0) {
          // New calls made directly on the shorter path could overtake calls we haven't passed to
          // the server yet: calls queued behind a streaming call that is still blocking, and calls
          // still waiting in call()'s evalLater() to be dispatched. Embargo new calls until all of
          // those have been dispatched. Our own evalLater() runs after the waiting calls', which
          // then join the stream queue if it's blocked, so we then wait for the queue to clear out.
          // Checking `blocked` now instead would queue our barrier ahead of them.
          //
          // The promise client we resolve to may outlive us, since callers can reach it through
          // getResolved(), so the embargo reaches us through a link that our destructor clears.
          // It must not hold a reference to us: we hold the promise client, so once nobody else
          // held either, the embargo would destroy the promise client while it resolves.
          auto& link = *embargoLink.emplace(kj::refcounted<EmbargoLink>(*this));
          auto promise = kj::evalLater([link = kj::addRef(link)]() -> kj::Promise<void> {
            KJ_IF_SOME(client, link->client) {
              if (client.blocked) {
                return kj::newAdaptedPromise<kj::Promise<void>, BlockedCall>(client);
              }
            }
            // If we're gone, so are the calls we waited for, since each held a reference to us.
            return kj::READY_NOW;
          }).then([hook = kj::mv(hook)]() mutable { return kj::mv(hook); });
          hook = newLocalPromiseClient(kj::mv(promise));
        }

        resolved = kj::mv(hook);
      }).fork();
    });
  }

  class BlockedCall {
  public:
    BlockedCall(kj::PromiseFulfiller<kj::Promise<void>>& fulfiller, LocalClient& client,
                uint64_t interfaceId, uint16_t methodId, CallContextHook& context)
        : fulfiller(fulfiller), client(client),
          interfaceId(interfaceId), methodId(methodId), context(context),
          prev(client.blockedCallsEnd) {
      *prev = *this;
      client.blockedCallsEnd = &next;
    }

    BlockedCall(kj::PromiseFulfiller<kj::Promise<void>>& fulfiller, LocalClient& client)
        : fulfiller(fulfiller), client(client), prev(client.blockedCallsEnd) {
      *prev = *this;
      client.blockedCallsEnd = &next;
    }

    ~BlockedCall() noexcept(false) {
      unlink();
    }

    void unblock() {
      unlink();
      KJ_IF_SOME(c, context) {
        fulfiller.fulfill(kj::evalNow([&]() {
          return client.callInternal(interfaceId, methodId, c);
        }));
      } else {
        // This is just a barrier.
        fulfiller.fulfill(kj::READY_NOW);
      }
    }

  private:
    kj::PromiseFulfiller<kj::Promise<void>>& fulfiller;
    LocalClient& client;
    uint64_t interfaceId = 0;
    uint16_t methodId = 0;
    kj::Maybe<CallContextHook&> context;

    kj::Maybe<BlockedCall&> next;
    kj::Maybe<BlockedCall&>* prev;

    void unlink() {
      if (prev != nullptr) {
        *prev = next;
        KJ_IF_SOME(n, next) {
          n.prev = prev;
        } else {
          client.blockedCallsEnd = prev;
        }
        prev = nullptr;
      }
    }
  };

  class BlockingScope {
  public:
    BlockingScope(LocalClient& client): client(client) {
      KJ_ASSERT(!client.blocked);
      client.blocked = true;
      client.streamingCallSettled = false;
    }
    BlockingScope(): client(kj::none) {}
    BlockingScope(BlockingScope&& other): client(other.client) { other.client = kj::none; }
    KJ_DISALLOW_COPY(BlockingScope);

    ~BlockingScope() noexcept(false) {
      KJ_IF_SOME(c, client) {
        if (!c.streamingCallSettled && c.brokenException == kj::none) {
          c.brokenException = KJ_EXCEPTION(DISCONNECTED,
              "A previous streaming call was canceled.");
        }
        c.unblock();
      }
    }

  private:
    kj::Maybe<LocalClient&> client;
  };

  class PendingCall {
    // Counts a call made through call() as pending until it is dispatched.

  public:
    PendingCall(LocalClient& client): client(client) { ++client.pendingCalls; }
    PendingCall(PendingCall&& other): client(other.client) { other.client = kj::none; }
    KJ_DISALLOW_COPY(PendingCall);
    ~PendingCall() noexcept(false) { dispatched(); }

    void dispatched() {
      KJ_IF_SOME(c, client) {
        --c.pendingCalls;
        client = kj::none;
      }
    }

  private:
    kj::Maybe<LocalClient&> client;
  };

  uint pendingCalls = 0;
  // Number of calls made through call() that are waiting in its evalLater() to be dispatched.

  struct EmbargoLink: public kj::Refcounted {
    // Lets the embargo in startResolveTask() reach us until we're destroyed.
    explicit EmbargoLink(LocalClient& client): client(client) {}
    kj::Maybe<LocalClient&> client;
  };
  kj::Maybe<kj::Own<EmbargoLink>> embargoLink;

  bool blocked = false;
  bool streamingCallSettled = false;
  kj::Maybe<kj::Exception> brokenException;
  kj::Maybe<BlockedCall&> blockedCalls;
  kj::Maybe<BlockedCall&>* blockedCallsEnd = &blockedCalls;

  void unblock() {
    blocked = false;
    while (!blocked) {
      KJ_IF_SOME(t, blockedCalls) {
        t.unblock();
      } else {
        break;
      }
    }
  }

  kj::Promise<void> callInternal(uint64_t interfaceId, uint16_t methodId,
                                 CallContextHook& context) {
    KJ_ASSERT(!blocked);

    KJ_IF_SOME(e, brokenException) {
      // Previous streaming call failed or was canceled, or capability was revoked, so everything
      // fails from now on.
      return e.clone();
    }

    // `server` can't be null here since `brokenException` is null.
    auto result = KJ_ASSERT_NONNULL(server)->dispatchCall(interfaceId, methodId,
                                       CallContext<AnyPointer, AnyPointer>(context));

    KJ_IF_SOME(r, revoker) {
      result.promise = r.wrap(kj::mv(result.promise));
    }

    if (result.isStreaming) {
      // Wrap streaming calls before `!result.allowCancellation`'s fork so that an uncancelable
      // streaming call keeps blocking subsequent calls (and propagates any exception) even if the
      // caller drops its promise.
      result.promise = result.promise.then([this]() {
        streamingCallSettled = true;
      }, [this](kj::Exception&& e) {
        streamingCallSettled = true;
        if (brokenException == kj::none) {
          brokenException = e.clone();
        }
        kj::throwRecoverableException(kj::mv(e));
      }).attach(BlockingScope(*this));
    }

    if (!result.allowCancellation) {
      // Make sure this call cannot be canceled by forking the promise and detaching one branch.
      auto fork = result.promise.attach(addRefToThis(), context.addRef()).fork();
      result.promise = fork.addBranch();
      fork.addBranch().detach([](kj::Exception&&) {
        // Exception from canceled call is silently discarded. The caller should have waited for
        // it if they cared.
      });
    }

    return kj::mv(result.promise);
  }
};

const uint LocalClient::BRAND = 0;

Capability::Client Capability::Server::thisCap() {
  auto& hook = KJ_REQUIRE_NONNULL(thisHook,
      "can't call thisCap() when no Clients are currently pointing at the object");
  return Client(hook.addRef());
}

kj::Rc<ClientHook> Capability::Client::makeLocalClient(kj::Own<Capability::Server>&& server) {
  KJ_IF_SOME(hook, server->thisHook) {
    // Use the existing hook. This is possible when the Server object is refcounted, hence allowing
    // `makeLocalClient()` to be called multiple times for the same Server.
    //
    // It's expected that the returned capability is a strong reference to the server. Therefore,
    // we should refuse to clone a revocable Client.
    KJ_REQUIRE(!kj::downcast<LocalClient>(hook).isRevocable(),
        "can't create additional Clients for a Server whose existing Client is revocable");
    return hook.addRef();
  } else {
    return kj::rc<LocalClient>(kj::mv(server));
  }
}

kj::Rc<ClientHook> Capability::Client::makeRevocableLocalClient(Capability::Server& server) {
  KJ_REQUIRE(server.thisHook == kj::none,
      "can't create revocable Client for Server that already has Clients pointing at it");

  auto result = kj::rc<LocalClient>(
      kj::Own<Capability::Server>(&server, kj::NullDisposer::instance), true /* revocable */);
  return result;
}
bool Capability::Client::isLocalClientShared(ClientHook& hook) {
  return kj::downcast<LocalClient>(hook).isShared();
}
void Capability::Client::revokeLocalClientIfShared(ClientHook& hook) {
  if (kj::downcast<LocalClient>(hook).isShared()) {
    revokeLocalClient(hook);
  }
}
void Capability::Client::revokeLocalClient(ClientHook& hook) {
  revokeLocalClient(hook, KJ_EXCEPTION(FAILED,
      "capability was revoked (RevocableServer was destroyed)"));
}
void Capability::Client::revokeLocalClient(ClientHook& hook, kj::Exception&& e) {
  kj::downcast<LocalClient>(hook).revoke(kj::mv(e));
}

kj::Rc<ClientHook> newLocalPromiseClient(kj::Promise<kj::Rc<ClientHook>>&& promise) {
  return kj::rc<QueuedClient>(kj::mv(promise));
}

kj::Rc<PipelineHook> newLocalPromisePipeline(
    kj::Promise<kj::Maybe<kj::Rc<PipelineHook>>>&& promise) {
  return kj::rc<QueuedPipeline>(kj::mv(promise), kj::none);
}

// =======================================================================================

namespace _ {  // private

class PipelineBuilderHook final: public PipelineHook {
public:
  PipelineBuilderHook(uint firstSegmentWords)
      : message(firstSegmentWords),
        root(message.getRoot<AnyPointer>()) {}

  kj::Rc<ClientHook> getPipelinedCap(kj::ArrayPtr<const PipelineOp> ops) override {
    return root.asReader().getPipelinedCap(ops);
  }

  MallocMessageBuilder message;
  AnyPointer::Builder root;
};

PipelineBuilderPair newPipelineBuilder(uint firstSegmentWords) {
  auto hook = kj::rc<PipelineBuilderHook>(firstSegmentWords);
  auto root = hook->root;
  return { root, kj::mv(hook) };
}

}  // namespace _ (private)

// =======================================================================================

namespace {

class BrokenPipeline final: public PipelineHook {
public:
  BrokenPipeline(const kj::Exception& exception): exception(exception.clone()) {}

  kj::Rc<ClientHook> getPipelinedCap(kj::ArrayPtr<const PipelineOp> ops) override;

private:
  kj::Exception exception;
};

class BrokenRequest final: public RequestHook {
public:
  BrokenRequest(const kj::Exception& exception, kj::Maybe<MessageSize> sizeHint)
      : exception(exception.clone()), message(firstSegmentSize(sizeHint)) {}

  RemotePromise<AnyPointer> send() override {
    return RemotePromise<AnyPointer>(exception.clone(),
        AnyPointer::Pipeline(kj::rc<BrokenPipeline>(exception)));
  }

  kj::Promise<void> sendStreaming() override {
    return exception.clone();
  }

  AnyPointer::Pipeline sendForPipeline() override {
    return AnyPointer::Pipeline(kj::rc<BrokenPipeline>(exception));
  }

  kj::Exception exception;
  MallocMessageBuilder message;
};

class BrokenClient final: public ClientHook {
public:
  BrokenClient(const kj::Exception& exception, bool resolved, const void* brand)
      : ClientHook(brand), exception(exception.clone()), resolved(resolved) {}
  BrokenClient(const kj::StringPtr description, bool resolved, const void* brand)
      : ClientHook(brand), exception(kj::Exception::Type::FAILED, "", 0, kj::str(description)),
        resolved(resolved) {}

  Request<AnyPointer, AnyPointer> newCall(
      uint64_t interfaceId, uint16_t methodId, kj::Maybe<MessageSize> sizeHint,
      CallHints hints) override {
    return newBrokenRequest(exception.clone(), sizeHint);
  }

  VoidPromiseAndPipeline call(uint64_t interfaceId, uint16_t methodId,
                              kj::Rc<CallContextHook> context, CallHints hints) override {
    return VoidPromiseAndPipeline { exception.clone(), kj::rc<BrokenPipeline>(exception) };
  }

  kj::Maybe<ClientHook&> getResolved() override {
    return kj::none;
  }

  kj::Maybe<kj::Promise<kj::Rc<ClientHook>>> whenMoreResolved() override {
    if (resolved) {
      return kj::none;
    } else {
      return kj::Promise<kj::Rc<ClientHook>>(exception.clone());
    }
  }

  kj::Maybe<int> getFd() override {
    return kj::none;
  }

  void debugInfo(kj::Vector<kj::ConstString>& chain) override {
    chain.add("broken"_kjc);
    chain.add(kj::str(exception));
  }

private:
  kj::Exception exception;
  bool resolved;
};

kj::Rc<ClientHook> BrokenPipeline::getPipelinedCap(kj::ArrayPtr<const PipelineOp> ops) {
  return kj::rc<BrokenClient>(exception, false, &ClientHook::BROKEN_CAPABILITY_BRAND);
}

kj::Rc<ClientHook> newNullCap() {
  // A null capability, unlike other broken capabilities, is considered resolved.
  return kj::rc<BrokenClient>("Called null capability.", true,
                              &ClientHook::NULL_CAPABILITY_BRAND);
}

}  // namespace

kj::Rc<ClientHook> newBrokenCap(kj::StringPtr reason) {
  return kj::rc<BrokenClient>(reason, false, &ClientHook::BROKEN_CAPABILITY_BRAND);
}

kj::Rc<ClientHook> newBrokenCap(kj::Exception&& reason) {
  return kj::rc<BrokenClient>(kj::mv(reason), false, &ClientHook::BROKEN_CAPABILITY_BRAND);
}

kj::Rc<PipelineHook> newBrokenPipeline(kj::Exception&& reason) {
  return kj::rc<BrokenPipeline>(kj::mv(reason));
}

Request<AnyPointer, AnyPointer> newBrokenRequest(
    kj::Exception&& reason, kj::Maybe<MessageSize> sizeHint) {
  auto hook = kj::heap<BrokenRequest>(kj::mv(reason), sizeHint);
  auto root = hook->message.getRoot<AnyPointer>();
  return Request<AnyPointer, AnyPointer>(root, kj::mv(hook));
}

// =======================================================================================

ReaderCapabilityTable::ReaderCapabilityTable(
    kj::Array<kj::Maybe<kj::Rc<ClientHook>>> table)
    : table(kj::mv(table)) {
  setGlobalBrokenCapFactoryForLayoutCpp(brokenCapFactory);
}

kj::Maybe<kj::Rc<ClientHook>> ReaderCapabilityTable::extractCap(uint index) {
  if (index < table.size()) {
    return table[index].map([](kj::Rc<ClientHook>& cap) { return cap.addRef(); });
  } else {
    return kj::none;
  }
}

BuilderCapabilityTable::BuilderCapabilityTable() {
  setGlobalBrokenCapFactoryForLayoutCpp(brokenCapFactory);
}

kj::Maybe<kj::Rc<ClientHook>> BuilderCapabilityTable::extractCap(uint index) {
  if (index < table.size()) {
    return table[index].map([](kj::Rc<ClientHook>& cap) { return cap.addRef(); });
  } else {
    return kj::none;
  }
}

uint BuilderCapabilityTable::injectCap(kj::Rc<ClientHook> cap) {
  uint result = table.size();
  table.add(kj::mv(cap));
  return result;
}

void BuilderCapabilityTable::dropCap(uint index) {
  KJ_ASSERT(index < table.size(), "Invalid capability descriptor in message.");
  table[index] = kj::none;
}

// =======================================================================================
// CapabilityServerSet

namespace _ {  // private

Capability::Client CapabilityServerSetBase::addInternal(
    kj::Own<Capability::Server>&& server, void* ptr) {
  KJ_REQUIRE(server->thisHook == kj::none,
      "can't add Server to CapabilityServerSet when it already has Clients pointing to it");

  return Capability::Client(kj::rc<LocalClient>(kj::mv(server), *this, ptr));
}

kj::Promise<void*> CapabilityServerSetBase::getLocalServerInternal(Capability::Client& client) {
  ClientHook* hook = client.hook.get();

  // Get the most-resolved-so-far version of the hook.
  for (;;) {
    KJ_IF_SOME(h, hook->getResolved()) {
      hook = &h;
    } else {
      break;
    }
  }

  // Try to unwrap that.
  if (hook->isBrand(&LocalClient::BRAND)) {
    KJ_IF_SOME(promise, kj::downcast<LocalClient>(*hook).getLocalServer(*this)) {
      // This is definitely a member of our set and will resolve to non-null. We just have to wait
      // for any existing streaming calls to complete.
      return kj::mv(promise);
    }
  }

  // OK, the capability isn't part of this set.
  KJ_IF_SOME(p, hook->whenMoreResolved()) {
    // This hook is an unresolved promise. It might resolve eventually to a local server, so wait
    // for it.
    return p.attach(hook->addRef())
        .then([this](kj::Rc<ClientHook>&& resolved) {
      Capability::Client client(kj::mv(resolved));
      return getLocalServerInternal(client);
    });
  } else {
    // Cap is settled, so it definitely will never resolve to a member of this set.
    return kj::implicitCast<void*>(nullptr);
  }
}

void* CapabilityServerSetBase::tryGetLocalServerSyncInternal(Capability::Client& client) {
  ClientHook* hook = client.hook.get();

  // Get the most-resolved-so-far version of the hook.
  for (;;) {
    KJ_IF_SOME(h, hook->getResolved()) {
      hook = &h;
    } else {
      break;
    }
  }

  // Try to unwrap that.
  if (hook->isBrand(&LocalClient::BRAND)) {
    return kj::downcast<LocalClient>(*hook).tryGetLocalServerSync(*this);
  }

  return nullptr;
}

}  // namespace _ (private)

}  // namespace capnp
