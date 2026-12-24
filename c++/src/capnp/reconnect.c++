// Copyright (c) 2020 Cloudflare, Inc. and contributors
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

#include "reconnect.h"

namespace capnp {

namespace {

const uint RECONNECT_BRAND = 0;

class ReconnectHook final: public ClientHook, public AutoReconnectController {
public:
  ReconnectHook(kj::Function<Capability::Client()> connectParam, bool lazy = false)
      : ClientHook(&RECONNECT_BRAND), connect(kj::mv(connectParam)),
        current(lazy ? kj::Maybe<kj::Rc<ClientHook>>() : ClientHook::from(connect())) {}

  Request<AnyPointer, AnyPointer> newCall(
      uint64_t interfaceId, uint16_t methodId, kj::Maybe<MessageSize> sizeHint,
      CallHints hints) override {
    auto result = getCurrent().newCall(interfaceId, methodId, sizeHint, hints);
    AnyPointer::Builder builder = result;
    auto hook = kj::heap<RequestImpl>(addRefToThis(), RequestHook::from(kj::mv(result)));
    return { builder, kj::mv(hook) };
  }

  VoidPromiseAndPipeline call(uint64_t interfaceId, uint16_t methodId,
                              kj::Rc<CallContextHook> context, CallHints hints) override {
    auto result = getCurrent().call(interfaceId, methodId, kj::mv(context), hints);
    if (hints.onlyPromisePipeline) {
      // Just in case the callee didn't implement the hint, replace its promise.
      result.promise = kj::NEVER_DONE;

      // TODO(bug): In this case we won't detect cancellation. This is essentially the same
      //   bug as described in `RequestImpl::send()` below, and will need the same solution.
    } else {
      wrap(result.promise);
    }
    return result;
  }

  kj::Maybe<ClientHook&> getResolved() override {
    // We can't let people resolve to the underlying capability because then we wouldn't be able
    // to redirect them later.
    return kj::none;
  }

  kj::Maybe<kj::Promise<kj::Rc<ClientHook>>> whenMoreResolved() override {
    return kj::none;
  }

  kj::Maybe<int> getFd() override {
    // It's not safe to return current->getFd() because normally callers wouldn't expect the FD to
    // change or go away over time, but this one could whenever we reconnect. If there's a use
    // case for being able to access the FD here, we'll need a different interface to do it.
    return kj::none;
  }

  void reset() override {
    // In-flight calls still belong to the old target, just as on an automatic disconnect.
    ++generation;
    current = kj::none;
  }

  // Zero is reserved for clients that are not local reconnect wrappers.
  uint64_t getGeneration() const { return generation; }

private:
  kj::Function<Capability::Client()> connect;
  kj::Maybe<kj::Rc<ClientHook>> current;
  uint64_t generation = 1;

  template <typename T>
  void wrap(kj::Promise<T>& promise) {
    promise = promise.catch_(
        [self = addRefToThis(), startGeneration = generation]
        (kj::Exception&& exception) mutable -> kj::Promise<T> {
      if (exception.getType() == kj::Exception::Type::DISCONNECTED &&
          self->generation == startGeneration) {
        self->generation++;
        KJ_IF_SOME(e2, kj::runCatchingExceptions([&]() {
          self->current = ClientHook::from(self->connect());
        })) {
          self->current = newBrokenCap(kj::mv(e2));
        }
      }
      return kj::mv(exception);
    });
  }

  ClientHook& getCurrent() {
    KJ_IF_SOME(c, current) {
      return *c;
    } else {
      return *current.emplace(ClientHook::from(connect()));
    }
  }

  class RequestImpl final: public RequestHook {
  public:
    RequestImpl(kj::Rc<ReconnectHook> parent, kj::Own<RequestHook> inner)
        : parent(kj::mv(parent)), inner(kj::mv(inner)) {}

    RemotePromise<AnyPointer> send() override {
      auto result = inner->send();
      // TODO(bug): If the returned promise is dropped, e.g. because the caller only cares about
      //   pipelining, then the DISCONNECTED exception will not be noticed. I suppose we have to
      //   split the promise and hold one branch, but we don't want to prevent cancellation, so
      //   we only want to hold that branch as long as the PipelineHook or some pipelined
      //   capability obtained through it lives. So we need a bunch of custom wrappers for that.
      //   Ugh.
      parent->wrap(result);
      return result;
    }

    kj::Promise<void> sendStreaming() override {
      auto result = inner->sendStreaming();
      parent->wrap(result);
      return result;
    }

    AnyPointer::Pipeline sendForPipeline() override {
      // TODO(bug): This definitely fails to detect disconnects; see comment in send().
      return inner->sendForPipeline();
    }

  private:
    kj::Rc<ReconnectHook> parent;
    kj::Own<RequestHook> inner;
  };
};

}  // namespace

uint64_t _::getAutoReconnectGeneration(Capability::Client& client) {
  auto hook = ClientHook::from(client);
  auto* target = hook.get();
  // A promised capability can resolve to a reconnect wrapper after the adapter is constructed.
  for (;;) {
    KJ_IF_SOME(resolved, target->getResolved()) {
      target = &resolved;
    } else {
      break;
    }
  }
  if (!target->isBrand(&RECONNECT_BRAND)) return 0;
  return kj::downcast<ReconnectHook>(*target).getGeneration();
}

Capability::Client autoReconnect(kj::Function<Capability::Client()> connect) {
  return Capability::Client(kj::rc<ReconnectHook>(kj::mv(connect)));
}

Capability::Client lazyAutoReconnect(kj::Function<Capability::Client()> connect) {
  return Capability::Client(kj::rc<ReconnectHook>(kj::mv(connect), true));
}

AutoReconnectClient<Capability::Client> lazyAutoReconnectWithController(
    kj::Function<Capability::Client()> connect) {
  auto hook = kj::rc<ReconnectHook>(kj::mv(connect), true);
  return AutoReconnectClient<Capability::Client>{
    .cap = Capability::Client(hook.addRef()),
    .controller = hook.toOwn(),
  };
}
}  // namespace capnp
