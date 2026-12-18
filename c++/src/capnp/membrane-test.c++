// Copyright (c) 2015 Sandstorm Development Group, Inc. and contributors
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

#include "membrane.h"
#include <kj/test.h>
#include "test-util.h"
#include <kj/function.h>
#include <kj/async-io.h>
#include "rpc-twoparty.h"

namespace capnp {
namespace _ {
namespace {

using Thing = test::TestMembrane::Thing;

class ThingImpl final: public Thing::Server {
public:
  ThingImpl(kj::StringPtr text): text(text) {}

protected:
  kj::Promise<void> passThrough(PassThroughContext context) override {
    context.getResults().setText(text);
    return kj::READY_NOW;
  }

  kj::Promise<void> intercept(InterceptContext context) override {
    context.getResults().setText(text);
    return kj::READY_NOW;
  }

private:
  kj::StringPtr text;
};

class TestMembraneImpl final: public test::TestMembrane::Server {
protected:
  kj::Promise<void> makeThing(MakeThingContext context) override {
    context.getResults().setThing(kj::heap<ThingImpl>("inside"));
    return kj::READY_NOW;
  }

  kj::Promise<void> callPassThrough(CallPassThroughContext context) override {
    auto params = context.getParams();
    auto req = params.getThing().passThroughRequest();
    if (params.getTailCall()) {
      return context.tailCall(kj::mv(req));
    } else {
      return req.send().then(
          [KJ_CPCAP(context)](Response<test::TestMembrane::Result>&& result) mutable {
        context.setResults(result);
      });
    }
  }

  kj::Promise<void> callIntercept(CallInterceptContext context) override {
    auto params = context.getParams();
    auto req = params.getThing().interceptRequest();
    if (params.getTailCall()) {
      return context.tailCall(kj::mv(req));
    } else {
      return req.send().then(
          [KJ_CPCAP(context)](Response<test::TestMembrane::Result>&& result) mutable {
        context.setResults(result);
      });
    }
  }

  kj::Promise<void> loopback(LoopbackContext context) override {
    context.getResults().setThing(context.getParams().getThing());
    return kj::READY_NOW;
  }

  kj::Promise<void> waitForever(WaitForeverContext context) override {
    return kj::NEVER_DONE;
  }
};

class MembranePolicyImpl: public MembranePolicy {
public:
  MembranePolicyImpl() = default;
  MembranePolicyImpl(kj::Maybe<kj::Promise<void>> revokePromise)
      : revokePromise(revokePromise.map([](kj::Promise<void>& p) { return p.fork(); })) {}

  kj::Maybe<Capability::Client> inboundCall(uint64_t interfaceId, uint16_t methodId,
                                            Capability::Client target) override {
    if (interfaceId == capnp::typeId<Thing>() && methodId == 1) {
      return Capability::Client(kj::heap<ThingImpl>("inbound"));
    } else {
      return kj::none;
    }
  }

  kj::Maybe<Capability::Client> outboundCall(uint64_t interfaceId, uint16_t methodId,
                                             Capability::Client target) override {
    if (interfaceId == capnp::typeId<Thing>() && methodId == 1) {
      return Capability::Client(kj::heap<ThingImpl>("outbound"));
    } else {
      return kj::none;
    }
  }

  kj::Maybe<kj::Promise<void>> onRevoked() override {
    return revokePromise.map([](kj::ForkedPromise<void>& fork) {
      return fork.addBranch();
    });
  }

  bool shouldResolveBeforeRedirecting() override { return true; }

private:
  kj::Maybe<kj::ForkedPromise<void>> revokePromise;
};

void testThingImpl(kj::WaitScope& waitScope, test::TestMembrane::Client membraned,
                   kj::Function<Thing::Client()> makeThing,
                   kj::StringPtr localPassThrough, kj::StringPtr localIntercept,
                   kj::StringPtr remotePassThrough, kj::StringPtr remoteIntercept) {
  KJ_EXPECT(makeThing().passThroughRequest().send().wait(waitScope).getText() == localPassThrough);
  KJ_EXPECT(makeThing().interceptRequest().send().wait(waitScope).getText() == localIntercept);

  {
    auto req = membraned.callPassThroughRequest();
    req.setThing(makeThing());
    req.setTailCall(false);
    KJ_EXPECT(req.send().wait(waitScope).getText() == remotePassThrough);
  }
  {
    auto req = membraned.callInterceptRequest();
    req.setThing(makeThing());
    req.setTailCall(false);
    KJ_EXPECT(req.send().wait(waitScope).getText() == remoteIntercept);
  }
  {
    auto req = membraned.callPassThroughRequest();
    req.setThing(makeThing());
    req.setTailCall(true);
    KJ_EXPECT(req.send().wait(waitScope).getText() == remotePassThrough);
  }
  {
    auto req = membraned.callInterceptRequest();
    req.setThing(makeThing());
    req.setTailCall(true);
    KJ_EXPECT(req.send().wait(waitScope).getText() == remoteIntercept);
  }
}

struct TestEnv {
  kj::EventLoop loop;
  kj::WaitScope waitScope;
  kj::Rc<MembranePolicy> policy;
  test::TestMembrane::Client membraned;

  TestEnv()
      : waitScope(loop),
        policy(kj::rc<MembranePolicyImpl>()),
        membraned(membrane(kj::heap<TestMembraneImpl>(), policy.addRef())) {}

  void testThing(kj::Function<Thing::Client()> makeThing,
                 kj::StringPtr localPassThrough, kj::StringPtr localIntercept,
                 kj::StringPtr remotePassThrough, kj::StringPtr remoteIntercept) {
    testThingImpl(waitScope, membraned, kj::mv(makeThing),
                  localPassThrough, localIntercept, remotePassThrough, remoteIntercept);
  }
};

KJ_TEST("call local object inside membrane") {
  TestEnv env;
  env.testThing([&]() {
    return env.membraned.makeThingRequest().send().wait(env.waitScope).getThing();
  }, "inside", "inbound", "inside", "inside");
}

KJ_TEST("noPromisePipelining call through membrane has no pipeline") {
  TestEnv env;
  auto thing = env.membraned.makeThingRequest().send().wait(env.waitScope).getThing();

  // passThrough() results contain no capabilities, so the generated code sets noPromisePipelining.
  auto promise = thing.passThroughRequest().send();
  KJ_EXPECT(PipelineHook::from(promise) == kj::none);

  KJ_EXPECT(promise.wait(env.waitScope).getText() == "inside");
}

KJ_TEST("call local promise inside membrane") {
  TestEnv env;
  env.testThing([&]() {
    return env.membraned.makeThingRequest().send().getThing();
  }, "inside", "inbound", "inside", "inside");
}

KJ_TEST("call local resolved promise inside membrane") {
  TestEnv env;
  env.testThing([&]() {
    auto thing = env.membraned.makeThingRequest().send().getThing();
    thing.whenResolved().wait(env.waitScope);
    return thing;
  }, "inside", "inbound", "inside", "inside");
}

KJ_TEST("call local object outside membrane") {
  TestEnv env;
  env.testThing([&]() {
    return kj::heap<ThingImpl>("outside");
  }, "outside", "outside", "outside", "outbound");
}

KJ_TEST("call local capability that has passed into and back out of membrane") {
  TestEnv env;
  env.testThing([&]() {
    auto req = env.membraned.loopbackRequest();
    req.setThing(kj::heap<ThingImpl>("outside"));
    return req.send().wait(env.waitScope).getThing();
  }, "outside", "outside", "outside", "outbound");
}

KJ_TEST("call local promise pointing into membrane that eventually resolves to outside") {
  TestEnv env;
  env.testThing([&]() {
    auto req = env.membraned.loopbackRequest();
    req.setThing(kj::heap<ThingImpl>("outside"));
    return req.send().getThing();
  }, "outside", "outside", "outside", "outbound");
}

KJ_TEST("apply membrane using copyOutOfMembrane() on struct") {
  TestEnv env;

  env.testThing([&]() {
    MallocMessageBuilder outsideBuilder;
    auto root = outsideBuilder.initRoot<test::TestContainMembrane>();
    root.setCap(kj::heap<ThingImpl>("inside"));
    MallocMessageBuilder insideBuilder;
    insideBuilder.adoptRoot(copyOutOfMembrane(
        root.asReader(), insideBuilder.getOrphanage(), env.policy.addRef()));
    return insideBuilder.getRoot<test::TestContainMembrane>().getCap();
  }, "inside", "inbound", "inside", "inside");
}

KJ_TEST("apply membrane using copyOutOfMembrane() on list") {
  TestEnv env;

  env.testThing([&]() {
    MallocMessageBuilder outsideBuilder;
    auto list = outsideBuilder.initRoot<test::TestContainMembrane>().initList(1);
    list.set(0, kj::heap<ThingImpl>("inside"));
    MallocMessageBuilder insideBuilder;
    insideBuilder.initRoot<test::TestContainMembrane>().adoptList(copyOutOfMembrane(
        list.asReader(), insideBuilder.getOrphanage(), env.policy.addRef()));
    return insideBuilder.getRoot<test::TestContainMembrane>().getList()[0];
  }, "inside", "inbound", "inside", "inside");
}

KJ_TEST("apply membrane using copyOutOfMembrane() on AnyPointer") {
  TestEnv env;

  env.testThing([&]() {
    MallocMessageBuilder outsideBuilder;
    auto ptr = outsideBuilder.initRoot<test::TestAnyPointer>().getAnyPointerField();
    ptr.setAs<test::TestMembrane::Thing>(kj::heap<ThingImpl>("inside"));
    MallocMessageBuilder insideBuilder;
    insideBuilder.initRoot<test::TestAnyPointer>().getAnyPointerField().adopt(copyOutOfMembrane(
        ptr.asReader(), insideBuilder.getOrphanage(), env.policy.addRef()));
    return insideBuilder.getRoot<test::TestAnyPointer>().getAnyPointerField()
        .getAs<test::TestMembrane::Thing>();
  }, "inside", "inbound", "inside", "inside");
}

KJ_TEST("apply membrane using copyIntoMembrane() on struct") {
  TestEnv env;

  MallocMessageBuilder outsideBuilder;
  auto root = outsideBuilder.initRoot<test::TestContainMembrane>();
  root.setCap(kj::heap<ThingImpl>("outside"));

  MallocMessageBuilder insideBuilder;
  insideBuilder.adoptRoot(copyIntoMembrane(
      root.asReader(), insideBuilder.getOrphanage(), env.policy.addRef()));
  auto thing = insideBuilder.getRoot<test::TestContainMembrane>().getCap();

  KJ_EXPECT(thing.passThroughRequest().send().wait(env.waitScope).getText() == "outside");
  KJ_EXPECT(thing.interceptRequest().send().wait(env.waitScope).getText() == "outbound");
}

KJ_TEST("MembraneHook::whenMoreResolved returns same value even when called concurrently.") {
  TestEnv env;

  auto paf = kj::newPromiseAndFulfiller<test::TestMembrane::Client>();
  test::TestMembrane::Client promCap(kj::mv(paf.promise));

  auto prom = promCap.whenResolved();
  prom = prom.then([promCap = kj::mv(promCap), &env]() mutable {
    auto membraned = membrane(kj::mv(promCap), env.policy.addRef());
    auto hook = ClientHook::from(membraned);

    auto arr = kj::heapArrayBuilder<kj::Promise<kj::Rc<ClientHook>>>(2);
    arr.add(KJ_ASSERT_NONNULL(hook->whenMoreResolved()));
    arr.add(KJ_ASSERT_NONNULL(hook->whenMoreResolved()));

    return kj::joinPromises(arr.finish()).attach(kj::mv(hook));
  }).then([](kj::Vector<kj::Rc<ClientHook>> hooks) {
    auto first = hooks[0].get();
    auto second = hooks[1].get();
    KJ_ASSERT(first == second);
  }).eagerlyEvaluate(nullptr);

  auto newClient = kj::heap<TestMembraneImpl>();
  paf.fulfiller->fulfill(kj::mv(newClient));
  prom.wait(env.waitScope);
}

struct TestRpcEnv {
  kj::EventLoop loop;
  kj::WaitScope waitScope;
  kj::TwoWayPipe pipe;
  TwoPartyClient client;
  TwoPartyClient server;
  test::TestMembrane::Client membraned;

  TestRpcEnv(kj::Maybe<kj::Promise<void>> revokePromise = kj::none)
      : waitScope(loop),
        pipe(kj::newTwoWayPipe()),
        client(*pipe.ends[0]),
        server(*pipe.ends[1],
               membrane(kj::heap<TestMembraneImpl>(),
                        kj::rc<MembranePolicyImpl>(kj::mv(revokePromise))),
               rpc::twoparty::Side::SERVER),
        membraned(client.bootstrap().castAs<test::TestMembrane>()) {}

  void testThing(kj::Function<Thing::Client()> makeThing,
                 kj::StringPtr localPassThrough, kj::StringPtr localIntercept,
                 kj::StringPtr remotePassThrough, kj::StringPtr remoteIntercept) {
    testThingImpl(waitScope, membraned, kj::mv(makeThing),
                  localPassThrough, localIntercept, remotePassThrough, remoteIntercept);
  }
};

KJ_TEST("call remote object inside membrane") {
  TestRpcEnv env;
  env.testThing([&]() {
    return env.membraned.makeThingRequest().send().wait(env.waitScope).getThing();
  }, "inside", "inbound", "inside", "inside");
}

KJ_TEST("call remote promise inside membrane") {
  TestRpcEnv env;
  env.testThing([&]() {
    return env.membraned.makeThingRequest().send().getThing();
  }, "inside", "inbound", "inside", "inside");
}

KJ_TEST("call remote resolved promise inside membrane") {
  TestEnv env;
  env.testThing([&]() {
    auto thing = env.membraned.makeThingRequest().send().getThing();
    thing.whenResolved().wait(env.waitScope);
    return thing;
  }, "inside", "inbound", "inside", "inside");
}

KJ_TEST("call remote object outside membrane") {
  TestRpcEnv env;
  env.testThing([&]() {
    return kj::heap<ThingImpl>("outside");
  }, "outside", "outside", "outside", "outbound");
}

KJ_TEST("call remote capability that has passed into and back out of membrane") {
  TestRpcEnv env;
  env.testThing([&]() {
    auto req = env.membraned.loopbackRequest();
    req.setThing(kj::heap<ThingImpl>("outside"));
    return req.send().wait(env.waitScope).getThing();
  }, "outside", "outside", "outside", "outbound");
}

KJ_TEST("call remote promise pointing into membrane that eventually resolves to outside") {
  TestRpcEnv env;
  env.testThing([&]() {
    auto req = env.membraned.loopbackRequest();
    req.setThing(kj::heap<ThingImpl>("outside"));
    return req.send().getThing();
  }, "outside", "outside", "outside", "outbound");
}

KJ_TEST("revoke membrane") {
  auto paf = kj::newPromiseAndFulfiller<void>();

  TestRpcEnv env(kj::mv(paf.promise));

  auto thing = env.membraned.makeThingRequest().send().wait(env.waitScope).getThing();

  auto callPromise = env.membraned.waitForeverRequest().send();

  KJ_EXPECT(!callPromise.poll(env.waitScope));

  paf.fulfiller->reject(KJ_EXCEPTION(DISCONNECTED, "foobar"));

  KJ_ASSERT(callPromise.poll(env.waitScope));
  KJ_EXPECT_THROW_MESSAGE("foobar", callPromise.wait(env.waitScope));

  KJ_EXPECT_THROW_MESSAGE("foobar",
      env.membraned.makeThingRequest().send().wait(env.waitScope));

  KJ_EXPECT_THROW_MESSAGE("foobar",
      thing.passThroughRequest().send().wait(env.waitScope));
}

KJ_TEST("error return over RPC releases membrane pipeline before Finish") {
  // Wraps an AsyncIoStream so the test can pause reads on the client side, preventing the client
  // from receiving Return and sending Finish while still allowing it to send a late pipelined Call.
  class GatedReadStream final: public kj::AsyncIoStream {
  public:
    explicit GatedReadStream(kj::AsyncIoStream& inner): inner(inner) {}

    void pauseReads() {
      auto paf = kj::newPromiseAndFulfiller<void>();
      gate = paf.promise.fork();
      gateFulfiller = kj::mv(paf.fulfiller);
    }

    void resumeReads() {
      KJ_IF_SOME(f, kj::mv(gateFulfiller)) {
        f->fulfill();
      }
      gate = kj::none;
    }

    kj::Promise<size_t> tryRead(void* buffer, size_t minBytes, size_t maxBytes) override {
      KJ_IF_SOME(g, gate) {
        return g.addBranch().then([this, buffer, minBytes, maxBytes]() {
          return inner.tryRead(buffer, minBytes, maxBytes);
        });
      }
      return inner.tryRead(buffer, minBytes, maxBytes);
    }

    kj::Promise<void> write(kj::ArrayPtr<const kj::byte> buffer) override {
      return inner.write(buffer);
    }
    kj::Promise<void> write(kj::ArrayPtr<const kj::ArrayPtr<const kj::byte>> pieces) override {
      return inner.write(pieces);
    }
    kj::Promise<void> whenWriteDisconnected() override { return inner.whenWriteDisconnected(); }
    void shutdownWrite() override { inner.shutdownWrite(); }

  private:
    kj::AsyncIoStream& inner;
    kj::Maybe<kj::ForkedPromise<void>> gate;
    kj::Maybe<kj::Own<kj::PromiseFulfiller<void>>> gateFulfiller;
  };

  class TrackingPolicy final: public MembranePolicy {
  public:
    explicit TrackingPolicy(bool& destroyed): destroyed(destroyed) {}
    ~TrackingPolicy() noexcept(false) override { destroyed = true; }
    kj::Maybe<Capability::Client> inboundCall(uint64_t, uint16_t, Capability::Client) override {
      return kj::none;
    }
    kj::Maybe<Capability::Client> outboundCall(uint64_t, uint16_t, Capability::Client) override {
      return kj::none;
    }

  private:
    bool& destroyed;
  };

  class FailingPipelineServer final: public test::TestPipeline::Server {
  public:
    FailingPipelineServer(kj::Promise<void> callPromise, kj::Own<kj::PromiseFulfiller<void>> started)
        : callPromise(kj::mv(callPromise)), started(kj::mv(started)) {}

    kj::Promise<void> getCap(GetCapContext) override {
      started->fulfill();
      return kj::mv(callPromise);
    }

  private:
    kj::Promise<void> callPromise;
    kj::Own<kj::PromiseFulfiller<void>> started;
  };

  class FactoryServer final: public test::TestInterface::Server {
  public:
    FactoryServer(kj::Promise<void> callPromise, kj::Own<kj::PromiseFulfiller<void>> started,
                  bool& policyDestroyed)
        : callPromise(kj::mv(callPromise)),
          started(kj::mv(started)),
          policyDestroyed(policyDestroyed) {}

    kj::Promise<void> getTestPipeline(GetTestPipelineContext context) override {
      context.getResults().setCap(membrane(
          kj::heap<FailingPipelineServer>(kj::mv(callPromise), kj::mv(started)),
          kj::rc<TrackingPolicy>(policyDestroyed)));
      return kj::READY_NOW;
    }

  private:
    kj::Promise<void> callPromise;
    kj::Own<kj::PromiseFulfiller<void>> started;
    bool& policyDestroyed;
  };

  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);
  auto pipe = kj::newTwoWayPipe();
  GatedReadStream clientStream(*pipe.ends[0]);

  auto callPaf = kj::newPromiseAndFulfiller<void>();
  auto startedPaf = kj::newPromiseAndFulfiller<void>();
  bool policyDestroyed = false;

  TwoPartyClient client(clientStream);
  TwoPartyClient server(
      *pipe.ends[1],
      kj::heap<FactoryServer>(kj::mv(callPaf.promise), kj::mv(startedPaf.fulfiller), policyDestroyed),
      rpc::twoparty::Side::SERVER);

  auto bootstrap = client.bootstrap().castAs<test::TestInterface>();
  auto pipeline = bootstrap.getTestPipelineRequest().send().wait(waitScope).getCap();

  auto sent = pipeline.getCapRequest().send();
  // Release the exported TestPipeline capability so only the answer pipeline holds the membrane.
  pipeline = nullptr;

  startedPaf.promise.wait(waitScope);
  // Let the Release message reach the server while the call is still pending.
  kj::yieldUntilWouldSleep().wait(waitScope);
  KJ_EXPECT(!policyDestroyed);

  // Pause client reads so the client cannot receive Return or send Finish yet.
  clientStream.pauseReads();
  callPaf.fulfiller->reject(KJ_EXCEPTION(FAILED, "pipeline boom"));
  kj::yieldUntilWouldSleep().wait(waitScope);

  // sendErrorReturn() must have swapped the answer's pipeline for a broken pipeline, releasing
  // the membrane before Finish arrives.
  KJ_EXPECT(policyDestroyed);

  // A late pipelined call arriving before Finish must still propagate the original error.
  auto pipelinedCall = sent.getOutBox().getCap().fooRequest().send();
  kj::yieldUntilWouldSleep().wait(waitScope);

  clientStream.resumeReads();
  KJ_EXPECT_THROW_MESSAGE("pipeline boom", sent.wait(waitScope));
  KJ_EXPECT_THROW_MESSAGE("pipeline boom", pipelinedCall.wait(waitScope));
}

KJ_TEST("membrane cap tables report inner size") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  uint observedParamsCapCount = 999;
  uint observedResultsCapCountInitial = 999;
  uint observedResultsCapCountAfterOne = 999;
  uint observedResultsCapCountAfterTwo = 999;

  class InspectingServer final: public Capability::Server {
  public:
    InspectingServer(uint& paramsCount, uint& resInitial, uint& resOne, uint& resTwo)
        : paramsCount(paramsCount), resInitial(resInitial), resOne(resOne), resTwo(resTwo) {}

    DispatchCallResult dispatchCall(
        uint64_t interfaceId, uint16_t methodId,
        CallContext<AnyPointer, AnyPointer> context) override {
      auto& hook = CallContextHook::from(context);

      // Params are imbued with MembraneCapTableReader.
      auto paramsPtr = PointerHelpers<AnyPointer>::getInternalReader(hook.getParams());
      KJ_ASSERT(paramsPtr.getCapTable() != nullptr);
      paramsCount = paramsPtr.getCapTable()->size();

      // Results are imbued with MembraneCapTableBuilder.
      auto resultsBuilder = hook.getResults(kj::none);
      auto resultsPtr = PointerHelpers<AnyPointer>::getInternalBuilder(
          AnyPointer::Builder(resultsBuilder));
      KJ_ASSERT(resultsPtr.getCapTable() != nullptr);
      resInitial = resultsPtr.getCapTable()->size();

      auto list = resultsBuilder.initAs<List<Thing>>(2);
      list.set(0, kj::heap<ThingImpl>("one"));
      resOne = resultsPtr.getCapTable()->size();
      list.set(1, kj::heap<ThingImpl>("two"));
      resTwo = resultsPtr.getCapTable()->size();

      return { kj::READY_NOW, false, false };
    }

  private:
    uint& paramsCount;
    uint& resInitial;
    uint& resOne;
    uint& resTwo;
  };

  kj::Rc<MembranePolicy> policy = kj::rc<MembranePolicyImpl>();
  Capability::Client client = membrane(
      Capability::Client(kj::heap<InspectingServer>(
          observedParamsCapCount,
          observedResultsCapCountInitial,
          observedResultsCapCountAfterOne,
          observedResultsCapCountAfterTwo)),
      policy.addRef());

  // Request builder is imbued with MembraneCapTableBuilder.
  auto req = client.typelessRequest(0, 0, kj::none, {});
  auto reqPtr = PointerHelpers<AnyPointer>::getInternalBuilder(AnyPointer::Builder(req));
  KJ_ASSERT(reqPtr.getCapTable() != nullptr);
  KJ_EXPECT(reqPtr.getCapTable()->size() == 0);

  auto paramCaps = req.initAs<List<Thing>>(2);
  paramCaps.set(0, kj::heap<ThingImpl>("p0"));
  KJ_EXPECT(reqPtr.getCapTable()->size() == 1);
  paramCaps.set(1, kj::heap<ThingImpl>("p1"));
  KJ_EXPECT(reqPtr.getCapTable()->size() == 2);

  // Response reader is imbued with MembraneCapTableReader.
  auto response = req.send().wait(waitScope);
  KJ_EXPECT(observedParamsCapCount == 2);
  KJ_EXPECT(observedResultsCapCountInitial == 0);
  KJ_EXPECT(observedResultsCapCountAfterOne == 1);
  KJ_EXPECT(observedResultsCapCountAfterTwo == 2);

  auto respPtr = PointerHelpers<AnyPointer>::getInternalReader(response);
  KJ_ASSERT(respPtr.getCapTable() != nullptr);
  KJ_EXPECT(respPtr.getCapTable()->size() == 2);

  // MembraneCapTableReader wrapping a reader with no inner cap table reports size 0 instead of
  // dereferencing null.
  {
    class NullResponseClientHook final: public ClientHook {
    public:
      Request<AnyPointer, AnyPointer> newCall(
          uint64_t interfaceId, uint16_t methodId,
          kj::Maybe<MessageSize> sizeHint, CallHints callHints) override {
        class NullRequestHook final: public RequestHook {
        public:
          NullRequestHook(): message(kj::heap<MallocMessageBuilder>()) {}
          RemotePromise<AnyPointer> send() override {
            class DummyResponseHook final: public ResponseHook {};
            return RemotePromise<AnyPointer>(
                Response<AnyPointer>(AnyPointer::Reader(), kj::heap<DummyResponseHook>()),
                AnyPointer::Pipeline(nullptr));
          }
          kj::Promise<void> sendStreaming() override { return kj::READY_NOW; }
          AnyPointer::Pipeline sendForPipeline() override { return AnyPointer::Pipeline(nullptr); }
          kj::Own<MallocMessageBuilder> message;
        };
        auto hook = kj::heap<NullRequestHook>();
        auto root = hook->message->getRoot<AnyPointer>();
        return Request<AnyPointer, AnyPointer>(root, kj::mv(hook));
      }
      VoidPromiseAndPipeline call(
          uint64_t interfaceId, uint16_t methodId,
          kj::Rc<CallContextHook> context, CallHints callHints) override {
        KJ_UNIMPLEMENTED("not used");
      }
      kj::Maybe<ClientHook&> getResolved() override { return kj::none; }
      kj::Maybe<kj::Promise<kj::Rc<ClientHook>>> whenMoreResolved() override { return kj::none; }
      kj::Maybe<int> getFd() override { return kj::none; }
    };

    Capability::Client nullClient = membrane(
        Capability::Client(kj::rc<NullResponseClientHook>()), policy.addRef());
    auto nullResponse = nullClient.typelessRequest(0, 0, kj::none, {}).send().wait(waitScope);
    auto nullRespPtr = PointerHelpers<AnyPointer>::getInternalReader(nullResponse);
    KJ_ASSERT(nullRespPtr.getCapTable() != nullptr);
    KJ_EXPECT(nullRespPtr.getCapTable()->size() == 0);
    KJ_EXPECT(nullRespPtr.getCapTable()->extractCap(0) == kj::none);
  }
}

}  // namespace
}  // namespace _
}  // namespace capnp
