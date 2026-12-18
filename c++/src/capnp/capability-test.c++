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

#include "schema.capnp.h"

#ifdef CAPNP_CAPABILITY_H_INCLUDED
#error "schema.capnp should not depend on capability.h, because it contains no interfaces."
#endif

#include <capnp/test.capnp.h>

#ifndef CAPNP_CAPABILITY_H_INCLUDED
#error "test.capnp did not include capability.h."
#endif

#include "capability.h"
#include "test-util.h"
#include <kj/debug.h>
#include <kj/compat/gtest.h>
#include <capnp/message.h>

namespace capnp {
namespace _ {
namespace {

TEST(Capability, Basic) {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  int callCount = 0;
  test::TestInterface::Client client(kj::heap<TestInterfaceImpl>(callCount));

  auto request1 = client.fooRequest();
  request1.setI(123);
  request1.setJ(true);
  auto promise1 = request1.send();

  auto request2 = client.bazRequest();
  initTestMessage(request2.initS());
  auto promise2 = request2.send();

  bool barFailed = false;
  auto request3 = client.barRequest();
  auto promise3 = request3.send().then(
      [](Response<test::TestInterface::BarResults>&& response) {
        ADD_FAILURE() << "Expected bar() call to fail.";
      }, [&](kj::Exception&& e) {
        EXPECT_EQ(kj::Exception::Type::UNIMPLEMENTED, e.getType());
        barFailed = true;
      });

  EXPECT_EQ(0, callCount);

  auto response1 = promise1.wait(waitScope);

  EXPECT_EQ("foo", response1.getX());

  auto response2 = promise2.wait(waitScope);

  promise3.wait(waitScope);

  EXPECT_EQ(2, callCount);
  EXPECT_TRUE(barFailed);
}

TEST(Capability, CapabilityList) {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  MallocMessageBuilder builder;
  auto root = builder.initRoot<test::TestListOfAny>();
  auto initCapList = root.initCapList(2);

  int callCount0 = 0;
  int callCount1 = 0;
  initCapList.set(0, kj::heap<TestInterfaceImpl>(callCount0));
  initCapList.set(1, kj::heap<TestInterfaceImpl>(callCount1));

  auto capList = root.getCapList();
  auto cap0 = capList[0].castAs<test::TestInterface>();
  auto cap1 = capList[1].castAs<test::TestInterface>();

  EXPECT_EQ(2u, root.getCapList().size());

  auto request0 = cap0.fooRequest();
  request0.setI(123);
  request0.setJ(true);
  EXPECT_EQ("foo", request0.send().wait(waitScope).getX());

  auto request1 = cap1.fooRequest();
  request1.setI(123);
  request1.setJ(true);
  EXPECT_EQ("foo", request1.send().wait(waitScope).getX());

  EXPECT_EQ(1, callCount0);
  EXPECT_EQ(1, callCount1);
}

TEST(Capability, Inheritance) {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  int callCount = 0;
  test::TestExtends::Client client1(kj::heap<TestExtendsImpl>(callCount));
  test::TestInterface::Client client2 = client1;
  auto client = client2.castAs<test::TestExtends>();

  auto request1 = client.fooRequest();
  request1.setI(321);
  auto promise1 = request1.send();

  auto request2 = client.graultRequest();
  auto promise2 = request2.send();

  EXPECT_EQ(0, callCount);

  auto response2 = promise2.wait(waitScope);

  checkTestMessage(response2);

  auto response1 = promise1.wait(waitScope);

  EXPECT_EQ("bar", response1.getX());

  EXPECT_EQ(2, callCount);
}

TEST(Capability, Pipelining) {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  int callCount = 0;
  int chainedCallCount = 0;
  test::TestPipeline::Client client(kj::heap<TestPipelineImpl>(callCount));

  auto request = client.getCapRequest();
  request.setN(234);
  request.setInCap(test::TestInterface::Client(kj::heap<TestInterfaceImpl>(chainedCallCount)));

  auto promise = request.send();

  auto pipelineRequest = promise.getOutBox().getCap().fooRequest();
  pipelineRequest.setI(321);
  auto pipelinePromise = pipelineRequest.send();

  auto pipelineRequest2 = promise.getOutBox().getCap().castAs<test::TestExtends>().graultRequest();
  auto pipelinePromise2 = pipelineRequest2.send();

  promise = nullptr;  // Just to be annoying, drop the original promise.

  EXPECT_EQ(0, callCount);
  EXPECT_EQ(0, chainedCallCount);

  auto response = pipelinePromise.wait(waitScope);
  EXPECT_EQ("bar", response.getX());

  auto response2 = pipelinePromise2.wait(waitScope);
  checkTestMessage(response2);

  EXPECT_EQ(3, callCount);
  EXPECT_EQ(1, chainedCallCount);
}

KJ_TEST("use pipeline after dropping response") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  int callCount = 0;
  int chainedCallCount = 0;
  test::TestPipeline::Client client(kj::heap<TestPipelineImpl>(callCount));

  auto request = client.getCapRequest();
  request.setN(234);
  request.setInCap(test::TestInterface::Client(kj::heap<TestInterfaceImpl>(chainedCallCount)));

  auto promise = request.send();
  test::TestPipeline::GetCapResults::Pipeline pipeline = kj::mv(promise);

  {
    auto response = promise.wait(waitScope);
    KJ_EXPECT(response.getS() == "bar");
  }

  auto pipelineRequest = pipeline.getOutBox().getCap().fooRequest();
  pipelineRequest.setI(321);
  auto pipelinePromise = pipelineRequest.send();

  auto pipelineRequest2 = pipeline.getOutBox().getCap().castAs<test::TestExtends>().graultRequest();
  auto pipelinePromise2 = pipelineRequest2.send();

  auto response = pipelinePromise.wait(waitScope);
  EXPECT_EQ("bar", response.getX());

  auto response2 = pipelinePromise2.wait(waitScope);
  checkTestMessage(response2);

  EXPECT_EQ(3, callCount);
  EXPECT_EQ(1, chainedCallCount);
}

void testSetPipeline(TestPipelineImpl::SetPipelineMode mode) {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  int callCount = 0;
  test::TestPipeline::Client client(kj::heap<TestPipelineImpl>(callCount, mode));

  auto promise = client.getCapPipelineOnlyRequest().send();

  auto pipelineRequest = promise.getOutBox().getCap().fooRequest();
  pipelineRequest.setI(321);
  auto pipelinePromise = pipelineRequest.send();

  auto pipelineRequest2 = promise.getOutBox().getCap().castAs<test::TestExtends>().graultRequest();
  auto pipelinePromise2 = pipelineRequest2.send();

  EXPECT_EQ(0, callCount);

  auto response = pipelinePromise.wait(waitScope);
  EXPECT_EQ("bar", response.getX());

  auto response2 = pipelinePromise2.wait(waitScope);
  checkTestMessage(response2);

  EXPECT_EQ(3, callCount);

  // The original promise never completed.
  KJ_EXPECT(!promise.poll(waitScope));
}

KJ_TEST("context.setPipeline") {
  testSetPipeline(TestPipelineImpl::SetPipelineMode::RVALUE);
}

KJ_TEST("context.setPipeline with lvalue") {
  testSetPipeline(TestPipelineImpl::SetPipelineMode::LVALUE);
}

class SetHooklessPipelineImpl final: public test::TestPipeline::Server {
  // Calls setPipeline() with a pipeline that has no hook, as returned by a call made with the
  // noPromisePipelining hint, then returns real results once `returnPromise` resolves.

public:
  SetHooklessPipelineImpl(int& callCount, kj::Promise<void> returnPromise, bool useLvalue)
      : callCount(callCount), returnPromise(kj::mv(returnPromise)), useLvalue(useLvalue) {}

  kj::Promise<void> getCapPipelineOnly(GetCapPipelineOnlyContext context) override {
    GetCapPipelineOnlyResults::Pipeline pipeline{AnyPointer::Pipeline(kj::none)};
    if (useLvalue) {
      context.setPipeline(pipeline);
    } else {
      context.setPipeline(kj::mv(pipeline));
    }

    return kj::mv(returnPromise).then([this, context]() mutable {
      context.getResults().initOutBox().setCap(kj::heap<TestExtendsImpl>(callCount));
    });
  }

private:
  int& callCount;
  kj::Promise<void> returnPromise;
  bool useLvalue;
};

void testSetHooklessPipeline(bool useLvalue) {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  int callCount = 0;
  auto paf = kj::newPromiseAndFulfiller<void>();
  test::TestPipeline::Client client(
      kj::heap<SetHooklessPipelineImpl>(callCount, kj::mv(paf.promise), useLvalue));

  auto promise = client.getCapPipelineOnlyRequest().send();

  auto pipelineRequest = promise.getOutBox().getCap().fooRequest();
  pipelineRequest.setI(321);
  auto pipelinePromise = pipelineRequest.send();

  // setPipeline() was a no-op, so the pipelined call waits for the call to return instead of
  // failing.
  KJ_EXPECT(!pipelinePromise.poll(waitScope));
  KJ_EXPECT(!promise.poll(waitScope));
  KJ_EXPECT(callCount == 0);

  paf.fulfiller->fulfill();

  KJ_EXPECT(pipelinePromise.wait(waitScope).getX() == "bar");
  promise.wait(waitScope);
  KJ_EXPECT(callCount == 1);
}

KJ_TEST("context.setPipeline with a pipeline without a hook is a no-op") {
  testSetHooklessPipeline(false);
}

KJ_TEST("context.setPipeline with an lvalue pipeline without a hook is a no-op") {
  testSetHooklessPipeline(true);
}

KJ_TEST("noPromisePipelining: call without capabilities in results has no pipeline") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  int callCount = 0;
  test::TestInterface::Client client(kj::heap<TestInterfaceImpl>(callCount));

  // foo() results contain no capabilities, so the generated code sets noPromisePipelining.
  auto request = client.fooRequest();
  request.setI(123);
  request.setJ(true);
  auto promise = request.send();
  KJ_EXPECT(PipelineHook::from(promise) == kj::none);

  KJ_EXPECT(promise.wait(waitScope).getX() == "foo");
}

KJ_TEST("noPromisePipelining: call queued on promise capability has no pipeline") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  auto paf = kj::newPromiseAndFulfiller<test::TestInterface::Client>();
  test::TestInterface::Client client(kj::mv(paf.promise));

  auto request = client.fooRequest();
  request.setI(123);
  request.setJ(true);
  auto promise = request.send();
  KJ_EXPECT(PipelineHook::from(promise) == kj::none);

  int callCount = 0;
  paf.fulfiller->fulfill(kj::heap<TestInterfaceImpl>(callCount));

  KJ_EXPECT(promise.wait(waitScope).getX() == "foo");
}

KJ_TEST("noPromisePipelining: pipelining on the result throws") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  int callCount = 0;
  test::TestInterface::Client client(kj::heap<TestInterfaceImpl>(callCount));

  // getTestPipeline() returns a capability, so we have to force the hint with a typeless request.
  auto promise = client.typelessRequest(typeId<test::TestInterface>(), 3, kj::none,
      { .noPromisePipelining = true }).send();
  KJ_EXPECT(PipelineHook::from(promise) == kj::none);
  KJ_EXPECT_THROW_MESSAGE("noPromisePipelining", promise.getPointerField(0).asCap());

  // The call itself still works.
  auto response = promise.wait(waitScope);
  KJ_EXPECT(response.getAs<test::TestInterface::GetTestPipelineResults>().hasCap());
}

KJ_TEST("AnyPointer::Pipeline without a hook") {
  AnyPointer::Pipeline pipeline(kj::none);
  KJ_EXPECT(PipelineHook::from(pipeline) == kj::none);
  KJ_EXPECT(PipelineHook::from(pipeline.noop()) == kj::none);
  KJ_EXPECT(PipelineHook::from(pipeline.getPointerField(0)) == kj::none);
  KJ_EXPECT_THROW_MESSAGE("noPromisePipelining", pipeline.asCap());
}

TEST(Capability, TailCall) {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  int calleeCallCount = 0;
  int callerCallCount = 0;

  test::TestTailCallee::Client callee(kj::heap<TestTailCalleeImpl>(calleeCallCount));
  test::TestTailCaller::Client caller(kj::heap<TestTailCallerImpl>(callerCallCount));

  auto request = caller.fooRequest();
  request.setI(456);
  request.setCallee(callee);

  auto promise = request.send();

  auto dependentCall0 = promise.getC().getCallSequenceRequest().send();

  auto response = promise.wait(waitScope);
  EXPECT_EQ(456, response.getI());
  EXPECT_EQ(456, response.getI());

  auto dependentCall1 = promise.getC().getCallSequenceRequest().send();

  auto dependentCall2 = response.getC().getCallSequenceRequest().send();

  EXPECT_EQ(0, dependentCall0.wait(waitScope).getN());
  EXPECT_EQ(1, dependentCall1.wait(waitScope).getN());
  EXPECT_EQ(2, dependentCall2.wait(waitScope).getN());

  EXPECT_EQ(1, calleeCallCount);
  EXPECT_EQ(1, callerCallCount);
}

class NoPipelineTailCallerImpl final: public test::TestTailCaller::Server {
  // Tail-calls the callee with a request that has the noPromisePipelining hint, so the tail call
  // produces no pipeline.

public:
  kj::Promise<void> foo(FooContext context) override {
    auto params = context.getParams();
    auto typeless = params.getCallee().typelessRequest(
        typeId<test::TestTailCallee>(), 0, kj::none, { .noPromisePipelining = true });
    auto tailParams = typeless.initAs<test::TestTailCallee::FooParams>();
    tailParams.setI(params.getI());
    tailParams.setT("from NoPipelineTailCallerImpl");
    return context.tailCall(
        Request<test::TestTailCallee::FooParams, test::TestTailCallee::TailResult>(
            tailParams, RequestHook::from(kj::mv(typeless))));
  }
};

KJ_TEST("tail call without a pipeline breaks pipelined calls") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  int calleeCallCount = 0;
  test::TestTailCallee::Client callee(kj::heap<TestTailCalleeImpl>(calleeCallCount));
  test::TestTailCaller::Client caller(kj::heap<NoPipelineTailCallerImpl>());

  auto request = caller.fooRequest();
  request.setI(456);
  request.setCallee(callee);
  auto promise = request.send();

  // Made before the tail call happens, so it is queued until the tail call's pipeline is known.
  auto dependentCall0 = promise.getC().getCallSequenceRequest().send();

  auto response = promise.wait(waitScope);
  KJ_EXPECT(response.getI() == 456);
  KJ_EXPECT(calleeCallCount == 1);

  // Made after the tail call's pipeline resolved to none.
  auto dependentCall1 = promise.getC().getCallSequenceRequest().send();

  KJ_EXPECT_THROW_MESSAGE("noPromisePipelining", dependentCall0.wait(waitScope));
  KJ_EXPECT_THROW_MESSAGE("noPromisePipelining", dependentCall1.wait(waitScope));

  // The response itself is still usable.
  KJ_EXPECT(response.getC().getCallSequenceRequest().send().wait(waitScope).getN() == 0);
}

KJ_TEST("newLocalPromisePipeline resolving to none breaks pipelined caps") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  auto paf = kj::newPromiseAndFulfiller<kj::Maybe<kj::Rc<PipelineHook>>>();
  auto pipeline = newLocalPromisePipeline(kj::mv(paf.promise));

  test::TestInterface::Client early(pipeline->getPipelinedCap(kj::ArrayPtr<const PipelineOp>()));
  auto earlyCall = early.fooRequest().send();

  paf.fulfiller->fulfill(kj::none);

  KJ_EXPECT_THROW_MESSAGE("noPromisePipelining", earlyCall.wait(waitScope));

  test::TestInterface::Client late(pipeline->getPipelinedCap(kj::ArrayPtr<const PipelineOp>()));
  KJ_EXPECT_THROW_MESSAGE("noPromisePipelining", late.fooRequest().send().wait(waitScope));
}

TEST(Capability, AsyncCancelation) {
  // Tests cancellation.

  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  auto paf = kj::newPromiseAndFulfiller<void>();
  bool destroyed = false;
  auto destructionPromise = paf.promise.then([&]() { destroyed = true; }).eagerlyEvaluate(nullptr);

  int callCount = 0;
  int handleCount = 0;

  test::TestMoreStuff::Client client(kj::heap<TestMoreStuffImpl>(callCount, handleCount));

  kj::Promise<void> promise = nullptr;

  bool returned = false;
  {
    auto request = client.expectCancelRequest();
    request.setCap(test::TestInterface::Client(kj::heap<TestCapDestructor>(kj::mv(paf.fulfiller))));
    promise = request.send().then(
        [&](Response<test::TestMoreStuff::ExpectCancelResults>&& response) {
      returned = true;
    }).eagerlyEvaluate(nullptr);
  }
  kj::yield().wait(waitScope);
  kj::yield().wait(waitScope);

  // We can detect that the method was canceled because it will drop the cap.
  EXPECT_FALSE(destroyed);
  EXPECT_FALSE(returned);

  promise = nullptr;  // request cancellation
  destructionPromise.wait(waitScope);

  EXPECT_TRUE(destroyed);
  EXPECT_FALSE(returned);
}

// =======================================================================================

TEST(Capability, DynamicClient) {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  int callCount = 0;
  DynamicCapability::Client client =
      test::TestInterface::Client(kj::heap<TestInterfaceImpl>(callCount));

  auto request1 = client.newRequest("foo");
  request1.set("i", 123);
  request1.set("j", true);
  auto promise1 = request1.send();

  auto request2 = client.newRequest("baz");
  initDynamicTestMessage(request2.init("s").as<DynamicStruct>());
  auto promise2 = request2.send();

  bool barFailed = false;
  auto request3 = client.newRequest("bar");
  auto promise3 = request3.send().then(
      [](Response<DynamicStruct>&& response) {
        ADD_FAILURE() << "Expected bar() call to fail.";
      }, [&](kj::Exception&& e) {
        EXPECT_EQ(kj::Exception::Type::UNIMPLEMENTED, e.getType());
        barFailed = true;
      });

  EXPECT_EQ(0, callCount);

  auto response1 = promise1.wait(waitScope);

  EXPECT_EQ("foo", response1.get("x").as<Text>());

  auto response2 = promise2.wait(waitScope);

  promise3.wait(waitScope);

  EXPECT_EQ(2, callCount);
  EXPECT_TRUE(barFailed);
}

TEST(Capability, DynamicClientInheritance) {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  int callCount = 0;

  DynamicCapability::Client client1 =
      test::TestExtends::Client(kj::heap<TestExtendsImpl>(callCount));
  EXPECT_EQ(Schema::from<test::TestExtends>(), client1.getSchema());
  EXPECT_NE(Schema::from<test::TestInterface>(), client1.getSchema());

  DynamicCapability::Client client2 = client1.upcast(Schema::from<test::TestInterface>());
  EXPECT_EQ(Schema::from<test::TestInterface>(), client2.getSchema());

  EXPECT_ANY_THROW(client2.upcast(Schema::from<test::TestExtends>()));
  auto client = client2.castAs<DynamicCapability>(Schema::from<test::TestExtends>());

  auto request1 = client.newRequest("foo");
  request1.set("i", 321);
  auto promise1 = request1.send();

  auto request2 = client.newRequest("grault");
  auto promise2 = request2.send();

  EXPECT_EQ(0, callCount);

  auto response2 = promise2.wait(waitScope);

  checkDynamicTestMessage(response2.as<DynamicStruct>());

  auto response1 = promise1.wait(waitScope);

  EXPECT_EQ("bar", response1.get("x").as<Text>());

  EXPECT_EQ(2, callCount);
}

TEST(Capability, DynamicClientPipelining) {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  int callCount = 0;
  int chainedCallCount = 0;
  DynamicCapability::Client client =
      test::TestPipeline::Client(kj::heap<TestPipelineImpl>(callCount));

  auto request = client.newRequest("getCap");
  request.set("n", 234);
  request.set("inCap", test::TestInterface::Client(kj::heap<TestInterfaceImpl>(chainedCallCount)));

  auto promise = request.send();

  auto outCap = promise.get("outBox").releaseAs<DynamicStruct>()
                       .get("cap").releaseAs<DynamicCapability>();
  auto pipelineRequest = outCap.newRequest("foo");
  pipelineRequest.set("i", 321);
  auto pipelinePromise = pipelineRequest.send();

  auto pipelineRequest2 = outCap.castAs<test::TestExtends>().graultRequest();
  auto pipelinePromise2 = pipelineRequest2.send();

  promise = nullptr;  // Just to be annoying, drop the original promise.

  EXPECT_EQ(0, callCount);
  EXPECT_EQ(0, chainedCallCount);

  auto response = pipelinePromise.wait(waitScope);
  EXPECT_EQ("bar", response.get("x").as<Text>());

  auto response2 = pipelinePromise2.wait(waitScope);
  checkTestMessage(response2);

  EXPECT_EQ(3, callCount);
  EXPECT_EQ(1, chainedCallCount);
}

TEST(Capability, DynamicClientPipelineAnyCap) {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  int callCount = 0;
  int chainedCallCount = 0;
  DynamicCapability::Client client =
      test::TestPipeline::Client(kj::heap<TestPipelineImpl>(callCount));

  auto request = client.newRequest("getAnyCap");
  request.set("n", 234);
  request.set("inCap", test::TestInterface::Client(kj::heap<TestInterfaceImpl>(chainedCallCount)));

  auto promise = request.send();

  auto outAnyCap = promise.get("outBox").releaseAs<DynamicStruct>()
                          .get("cap").releaseAs<DynamicCapability>();

  EXPECT_EQ(Schema::from<Capability>(), outAnyCap.getSchema());
  auto outCap = outAnyCap.castAs<DynamicCapability>(Schema::from<test::TestInterface>());

  auto pipelineRequest = outCap.newRequest("foo");
  pipelineRequest.set("i", 321);
  auto pipelinePromise = pipelineRequest.send();

  auto pipelineRequest2 = outCap.castAs<test::TestExtends>().graultRequest();
  auto pipelinePromise2 = pipelineRequest2.send();

  promise = nullptr;  // Just to be annoying, drop the original promise.

  EXPECT_EQ(0, callCount);
  EXPECT_EQ(0, chainedCallCount);

  auto response = pipelinePromise.wait(waitScope);
  EXPECT_EQ("bar", response.get("x").as<Text>());

  auto response2 = pipelinePromise2.wait(waitScope);
  checkTestMessage(response2);

  EXPECT_EQ(3, callCount);
  EXPECT_EQ(1, chainedCallCount);
}

// =======================================================================================

class TestInterfaceDynamicImpl final: public DynamicCapability::Server {
public:
  TestInterfaceDynamicImpl(int& callCount)
      : DynamicCapability::Server(Schema::from<test::TestInterface>()),
        callCount(callCount) {}

  int& callCount;

  kj::Promise<void> call(InterfaceSchema::Method method,
                         CallContext<DynamicStruct, DynamicStruct> context) override {
    auto methodName = method.getProto().getName();
    if (methodName == "foo") {
      ++callCount;
      auto params = context.getParams();
      EXPECT_EQ(123, params.get("i").as<int>());
      EXPECT_TRUE(params.get("j").as<bool>());
      context.getResults().set("x", "foo");
      return kj::READY_NOW;
    } else if (methodName == "baz") {
      ++callCount;
      auto params = context.getParams();
      checkDynamicTestMessage(params.get("s").as<DynamicStruct>());
      context.releaseParams();
      EXPECT_ANY_THROW(context.getParams());
      return kj::READY_NOW;
    } else {
      KJ_UNIMPLEMENTED("Method not implemented", methodName);
    }
  }
};

TEST(Capability, DynamicServer) {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  int callCount = 0;
  test::TestInterface::Client client =
      DynamicCapability::Client(kj::heap<TestInterfaceDynamicImpl>(callCount))
          .castAs<test::TestInterface>();

  auto request1 = client.fooRequest();
  request1.setI(123);
  request1.setJ(true);
  auto promise1 = request1.send();

  auto request2 = client.bazRequest();
  initTestMessage(request2.initS());
  auto promise2 = request2.send();

  bool barFailed = false;
  auto request3 = client.barRequest();
  auto promise3 = request3.send().then(
      [](Response<test::TestInterface::BarResults>&& response) {
        ADD_FAILURE() << "Expected bar() call to fail.";
      }, [&](kj::Exception&& e) {
        EXPECT_EQ(kj::Exception::Type::UNIMPLEMENTED, e.getType());
        barFailed = true;
      });

  EXPECT_EQ(0, callCount);

  auto response1 = promise1.wait(waitScope);

  EXPECT_EQ("foo", response1.getX());

  auto response2 = promise2.wait(waitScope);

  promise3.wait(waitScope);

  EXPECT_EQ(2, callCount);
  EXPECT_TRUE(barFailed);
}

class TestExtendsDynamicImpl final: public DynamicCapability::Server {
public:
  TestExtendsDynamicImpl(int& callCount)
      : DynamicCapability::Server(Schema::from<test::TestExtends>()),
        callCount(callCount) {}

  int& callCount;

  kj::Promise<void> call(InterfaceSchema::Method method,
                         CallContext<DynamicStruct, DynamicStruct> context) override {
    auto methodName = method.getProto().getName();
    if (methodName == "foo") {
      ++callCount;
      auto params = context.getParams();
      EXPECT_EQ(321, params.get("i").as<int>());
      EXPECT_FALSE(params.get("j").as<bool>());
      context.getResults().set("x", "bar");
      return kj::READY_NOW;
    } else if (methodName == "grault") {
      ++callCount;
      context.releaseParams();
      initDynamicTestMessage(context.getResults());
      return kj::READY_NOW;
    } else {
      KJ_FAIL_ASSERT("Method not implemented", methodName);
    }
  }
};

TEST(Capability, DynamicServerInheritance) {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  int callCount = 0;
  test::TestExtends::Client client1 =
      DynamicCapability::Client(kj::heap<TestExtendsDynamicImpl>(callCount))
          .castAs<test::TestExtends>();
  test::TestInterface::Client client2 = client1;
  auto client = client2.castAs<test::TestExtends>();

  auto request1 = client.fooRequest();
  request1.setI(321);
  auto promise1 = request1.send();

  auto request2 = client.graultRequest();
  auto promise2 = request2.send();

  EXPECT_EQ(0, callCount);

  auto response2 = promise2.wait(waitScope);

  checkTestMessage(response2);

  auto response1 = promise1.wait(waitScope);

  EXPECT_EQ("bar", response1.getX());

  EXPECT_EQ(2, callCount);
}

class TestPipelineDynamicImpl final: public DynamicCapability::Server {
public:
  TestPipelineDynamicImpl(int& callCount)
      : DynamicCapability::Server(Schema::from<test::TestPipeline>()),
        callCount(callCount) {}

  int& callCount;

  kj::Promise<void> call(InterfaceSchema::Method method,
                         CallContext<DynamicStruct, DynamicStruct> context) override {
    auto methodName = method.getProto().getName();
    if (methodName == "getCap") {
      ++callCount;

      auto params = context.getParams();
      EXPECT_EQ(234, params.get("n").as<uint32_t>());

      auto cap = params.get("inCap").as<DynamicCapability>();
      context.releaseParams();

      auto request = cap.newRequest("foo");
      request.set("i", 123);
      request.set("j", true);

      return request.send().then(
          [this,KJ_CPCAP(context)](capnp::Response<DynamicStruct>&& response) mutable {
            EXPECT_EQ("foo", response.get("x").as<Text>());

            auto result = context.getResults();
            result.set("s", "bar");

            auto box = result.init("outBox").as<DynamicStruct>();

            // Too lazy to write a whole separate test for each of these cases...  so just make
            // sure they both compile here, and only actually test the latter.
            box.set("cap", kj::heap<TestExtendsDynamicImpl>(callCount));
#if __GNUG__ && !__clang__ && __GNUG__ == 4 && __GNUC_MINOR__ == 9
            // The last line in this block tickles a bug in Debian G++ 4.9.2 that is not present
            // in 4.8.x nor in 4.9.4:
            //     https://bugs.debian.org/cgi-bin/bugreport.cgi?bug=781060
            //
            // Unfortunately 4.9.2 is present on many Debian Jessie systems..
            //
            // For the moment, we can get away with skipping the last line as the previous line
            // will set things up in a way that allows the test to complete successfully.
            return;
#endif
            box.set("cap", kj::heap<TestExtendsImpl>(callCount));
          });
    } else {
      KJ_FAIL_ASSERT("Method not implemented", methodName);
    }
  }
};

TEST(Capability, DynamicServerPipelining) {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  int callCount = 0;
  int chainedCallCount = 0;
  test::TestPipeline::Client client =
      DynamicCapability::Client(kj::heap<TestPipelineDynamicImpl>(callCount))
          .castAs<test::TestPipeline>();

  auto request = client.getCapRequest();
  request.setN(234);
  request.setInCap(test::TestInterface::Client(kj::heap<TestInterfaceImpl>(chainedCallCount)));

  auto promise = request.send();

  auto pipelineRequest = promise.getOutBox().getCap().fooRequest();
  pipelineRequest.setI(321);
  auto pipelinePromise = pipelineRequest.send();

  auto pipelineRequest2 = promise.getOutBox().getCap().castAs<test::TestExtends>().graultRequest();
  auto pipelinePromise2 = pipelineRequest2.send();

  promise = nullptr;  // Just to be annoying, drop the original promise.

  EXPECT_EQ(0, callCount);
  EXPECT_EQ(0, chainedCallCount);

  auto response = pipelinePromise.wait(waitScope);
  EXPECT_EQ("bar", response.getX());

  auto response2 = pipelinePromise2.wait(waitScope);
  checkTestMessage(response2);

  EXPECT_EQ(3, callCount);
  EXPECT_EQ(1, chainedCallCount);
}

class TestTailCallerDynamicImpl final: public DynamicCapability::Server {
public:
  TestTailCallerDynamicImpl(int& callCount)
      : DynamicCapability::Server(Schema::from<test::TestTailCaller>()),
        callCount(callCount) {}

  int& callCount;

  kj::Promise<void> call(InterfaceSchema::Method method,
                         CallContext<DynamicStruct, DynamicStruct> context) override {
    auto methodName = method.getProto().getName();
    if (methodName == "foo") {
      ++callCount;

      auto params = context.getParams();
      auto tailRequest = params.get("callee").as<DynamicCapability>().newRequest("foo");
      tailRequest.set("i", params.get("i"));
      tailRequest.set("t", "from TestTailCaller");
      return context.tailCall(kj::mv(tailRequest));
    } else {
      KJ_FAIL_ASSERT("Method not implemented", methodName);
    }
  }
};

TEST(Capability, DynamicServerTailCall) {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  int calleeCallCount = 0;
  int callerCallCount = 0;

  test::TestTailCallee::Client callee(kj::heap<TestTailCalleeImpl>(calleeCallCount));
  test::TestTailCaller::Client caller =
      DynamicCapability::Client(kj::heap<TestTailCallerDynamicImpl>(callerCallCount))
          .castAs<test::TestTailCaller>();

  auto request = caller.fooRequest();
  request.setI(456);
  request.setCallee(callee);

  auto promise = request.send();

  auto dependentCall0 = promise.getC().getCallSequenceRequest().send();

  auto response = promise.wait(waitScope);
  EXPECT_EQ(456, response.getI());
  EXPECT_EQ(456, response.getI());

  auto dependentCall1 = promise.getC().getCallSequenceRequest().send();

  auto dependentCall2 = response.getC().getCallSequenceRequest().send();

  EXPECT_EQ(0, dependentCall0.wait(waitScope).getN());
  EXPECT_EQ(1, dependentCall1.wait(waitScope).getN());
  EXPECT_EQ(2, dependentCall2.wait(waitScope).getN());

  EXPECT_EQ(1, calleeCallCount);
  EXPECT_EQ(1, callerCallCount);
}

// =======================================================================================

void verifyClient(test::TestInterface::Client client, const int& callCount,
                  kj::WaitScope& waitScope) {
  int origCount = callCount;
  auto request = client.fooRequest();
  request.setI(123);
  request.setJ(true);
  auto response = request.send().wait(waitScope);
  EXPECT_EQ("foo", response.getX());
  EXPECT_EQ(origCount + 1, callCount);
}

void verifyClient(DynamicCapability::Client client, const int& callCount,
                  kj::WaitScope& waitScope) {
  int origCount = callCount;
  auto request = client.newRequest("foo");
  request.set("i", 123);
  request.set("j", true);
  auto response = request.send().wait(waitScope);
  EXPECT_EQ("foo", response.get("x").as<Text>());
  EXPECT_EQ(origCount + 1, callCount);
}

TEST(Capability, AnyPointersAndOrphans) {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  int callCount1 = 0;
  int callCount2 = 0;

  // We use a TestPipeline instance here merely as a way to conveniently obtain an imbued message
  // instance.
  test::TestPipeline::Client baseClient(nullptr);
  test::TestInterface::Client client1(kj::heap<TestInterfaceImpl>(callCount1));
  test::TestInterface::Client client2(kj::heap<TestInterfaceImpl>(callCount2));

  auto request = baseClient.testPointersRequest();
  request.setCap(client1);

  EXPECT_TRUE(request.hasCap());

  Orphan<test::TestInterface> orphan = request.disownCap();
  EXPECT_FALSE(orphan == nullptr);

  EXPECT_FALSE(request.hasCap());

  verifyClient(orphan.get(), callCount1, waitScope);
  verifyClient(orphan.getReader(), callCount1, waitScope);

  request.getObj().adopt(kj::mv(orphan));
  EXPECT_TRUE(orphan == nullptr);

  verifyClient(request.getObj().getAs<test::TestInterface>(), callCount1, waitScope);
  verifyClient(request.asReader().getObj().getAs<test::TestInterface>(), callCount1, waitScope);
  verifyClient(request.getObj().getAs<DynamicCapability>(
      Schema::from<test::TestInterface>()), callCount1, waitScope);
  verifyClient(request.asReader().getObj().getAs<DynamicCapability>(
      Schema::from<test::TestInterface>()), callCount1, waitScope);

  request.getObj().clear();
  EXPECT_FALSE(request.hasObj());

  request.getObj().setAs<test::TestInterface>(client2);
  verifyClient(request.getObj().getAs<test::TestInterface>(), callCount2, waitScope);

  Orphan<DynamicCapability> dynamicOrphan = request.getObj().disownAs<DynamicCapability>(
      Schema::from<test::TestInterface>());
  verifyClient(dynamicOrphan.get(), callCount2, waitScope);
  verifyClient(dynamicOrphan.getReader(), callCount2, waitScope);

  Orphan<DynamicValue> dynamicValueOrphan = kj::mv(dynamicOrphan);
  verifyClient(dynamicValueOrphan.get().as<DynamicCapability>(), callCount2, waitScope);

  orphan = dynamicValueOrphan.releaseAs<test::TestInterface>();
  EXPECT_FALSE(orphan == nullptr);
  verifyClient(orphan.get(), callCount2, waitScope);

  request.adoptCap(kj::mv(orphan));
  EXPECT_TRUE(orphan == nullptr);

  verifyClient(request.getCap(), callCount2, waitScope);

  Orphan<DynamicCapability> dynamicOrphan2 = request.disownCap();
  verifyClient(dynamicOrphan2.get(), callCount2, waitScope);
  verifyClient(dynamicOrphan2.getReader(), callCount2, waitScope);
}

TEST(Capability, Lists) {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  int callCount1 = 0;
  int callCount2 = 0;
  int callCount3 = 0;
  test::TestPipeline::Client baseClient(kj::heap<TestPipelineImpl>(callCount1));
  test::TestInterface::Client client1(kj::heap<TestInterfaceImpl>(callCount1));
  test::TestInterface::Client client2(kj::heap<TestInterfaceImpl>(callCount2));
  test::TestInterface::Client client3(kj::heap<TestInterfaceImpl>(callCount3));

  auto request = baseClient.testPointersRequest();

  auto list = request.initList(3);
  list.set(0, client1);
  list.set(1, client2);
  list.set(2, client3);

  verifyClient(list[0], callCount1, waitScope);
  verifyClient(list[1], callCount2, waitScope);
  verifyClient(list[2], callCount3, waitScope);

  auto listReader = request.asReader().getList();
  verifyClient(listReader[0], callCount1, waitScope);
  verifyClient(listReader[1], callCount2, waitScope);
  verifyClient(listReader[2], callCount3, waitScope);

  auto dynamicList = toDynamic(list);
  verifyClient(dynamicList[0].as<DynamicCapability>(), callCount1, waitScope);
  verifyClient(dynamicList[1].as<DynamicCapability>(), callCount2, waitScope);
  verifyClient(dynamicList[2].as<DynamicCapability>(), callCount3, waitScope);

  auto dynamicListReader = toDynamic(listReader);
  verifyClient(dynamicListReader[0].as<DynamicCapability>(), callCount1, waitScope);
  verifyClient(dynamicListReader[1].as<DynamicCapability>(), callCount2, waitScope);
  verifyClient(dynamicListReader[2].as<DynamicCapability>(), callCount3, waitScope);
}

TEST(Capability, KeywordMethods) {
  // Verify that keywords are only munged where necessary.

  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);
  bool called = false;

  class TestKeywordMethodsImpl final: public test::TestKeywordMethods::Server {
  public:
    TestKeywordMethodsImpl(bool& called): called(called) {}

    kj::Promise<void> delete_(DeleteContext context) override {
      called = true;
      return kj::READY_NOW;
    }

  private:
    bool& called;
  };

  test::TestKeywordMethods::Client client = kj::heap<TestKeywordMethodsImpl>(called);
  client.deleteRequest().send().wait(waitScope);

  EXPECT_TRUE(called);
}

TEST(Capability, Generics) {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  typedef test::TestGenerics<TestAllTypes>::Interface<List<uint32_t>> Interface;
  Interface::Client client = nullptr;

  auto request = client.callRequest();
  request.setBaz("hello");
  initTestMessage(request.initInnerBound().initFoo());
  initTestMessage(request.initInnerUnbound().getFoo().initAs<TestAllTypes>());

  auto promise = request.send().then([](capnp::Response<Interface::CallResults>&& response) {
    // This doesn't actually execute; we're just checking that it compiles.
    List<uint32_t>::Reader qux = response.getQux();
    qux.size();
    checkTestMessage(response.getGen().getFoo());
  }, [](kj::Exception&& e) {
    // Ignore exception (which we'll always get because we're calling a null capability).
  });

  promise.wait(waitScope);

  // Check that asGeneric<>() compiles.
  test::TestGenerics<TestAllTypes>::Interface<>::Client castClient = client.asGeneric<>();
  test::TestGenerics<TestAllTypes>::Interface<TestAllTypes>::Client castClient2 =
      client.asGeneric<TestAllTypes>();
  test::TestGenerics<>::Interface<List<uint32_t>>::Client castClient3 = client.asTestGenericsGeneric<>();
}

TEST(Capability, Generics2) {
  MallocMessageBuilder builder;
  auto root = builder.getRoot<test::TestUseGenerics>();

  root.initCap().setFoo(test::TestInterface::Client(nullptr));
}

TEST(Capability, ImplicitParams) {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  typedef test::TestImplicitMethodParams Interface;
  Interface::Client client = nullptr;

  capnp::Request<Interface::CallParams<Text, TestAllTypes>,
                 test::TestGenerics<Text, TestAllTypes>> request =
      client.callRequest<Text, TestAllTypes>();
  request.setFoo("hello");
  initTestMessage(request.initBar());

  auto promise = request.send()
      .then([](capnp::Response<test::TestGenerics<Text, TestAllTypes>>&& response) {
    // This doesn't actually execute; we're just checking that it compiles.
    Text::Reader text = response.getFoo();
    text.size();
    checkTestMessage(response.getRev().getFoo());
  }, [](kj::Exception&& e) {});

  promise.wait(waitScope);
}

TEST(Capability, CapabilityServerSet) {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  CapabilityServerSet<test::TestInterface> set1, set2;

  int callCount = 0;
  test::TestInterface::Client clientStandalone(kj::heap<TestInterfaceImpl>(callCount));
  test::TestInterface::Client clientNull = nullptr;

  auto ownServer1 = kj::heap<TestInterfaceImpl>(callCount);
  auto& server1 = *ownServer1;
  test::TestInterface::Client client1 = set1.add(kj::mv(ownServer1));

  auto ownServer2 = kj::heap<TestInterfaceImpl>(callCount);
  auto& server2 = *ownServer2;
  test::TestInterface::Client client2 = set2.add(kj::mv(ownServer2));

  // Getting the local server using the correct set works.
  EXPECT_EQ(&server1, &KJ_ASSERT_NONNULL(set1.getLocalServer(client1).wait(waitScope)));
  EXPECT_EQ(&server2, &KJ_ASSERT_NONNULL(set2.getLocalServer(client2).wait(waitScope)));

  EXPECT_EQ(&server1, &KJ_ASSERT_NONNULL(set1.tryGetLocalServerSync(client1)));
  EXPECT_EQ(&server2, &KJ_ASSERT_NONNULL(set2.tryGetLocalServerSync(client2)));

  // Getting the local server using the wrong set doesn't work.
  EXPECT_TRUE(set1.getLocalServer(client2).wait(waitScope) == kj::none);
  EXPECT_TRUE(set2.getLocalServer(client1).wait(waitScope) == kj::none);
  EXPECT_TRUE(set1.getLocalServer(clientStandalone).wait(waitScope) == kj::none);
  EXPECT_TRUE(set1.getLocalServer(clientNull).wait(waitScope) == kj::none);

  EXPECT_TRUE(set1.tryGetLocalServerSync(client2) == kj::none);
  EXPECT_TRUE(set2.tryGetLocalServerSync(client1) == kj::none);
  EXPECT_TRUE(set1.tryGetLocalServerSync(clientStandalone) == kj::none);
  EXPECT_TRUE(set1.tryGetLocalServerSync(clientNull) == kj::none);

  // A promise client waits to be resolved.
  auto paf = kj::newPromiseAndFulfiller<test::TestInterface::Client>();
  test::TestInterface::Client clientPromise = kj::mv(paf.promise);

  auto errorPaf = kj::newPromiseAndFulfiller<test::TestInterface::Client>();
  test::TestInterface::Client errorPromise = kj::mv(errorPaf.promise);

  // tryGetLocalServerSync() fails on unresolved promises
  KJ_EXPECT(set1.tryGetLocalServerSync(clientPromise) == kj::none);
  KJ_EXPECT(set2.tryGetLocalServerSync(clientPromise) == kj::none);
  KJ_EXPECT(set1.tryGetLocalServerSync(errorPromise) == kj::none);

  bool resolved1 = false, resolved2 = false, resolved3 = false;
  auto promise1 = set1.getLocalServer(clientPromise)
      .then([&](kj::Maybe<test::TestInterface::Server&> server) {
    resolved1 = true;
    EXPECT_EQ(&server1, &KJ_ASSERT_NONNULL(server));
  });
  auto promise2 = set2.getLocalServer(clientPromise)
      .then([&](kj::Maybe<test::TestInterface::Server&> server) {
    resolved2 = true;
    EXPECT_TRUE(server == kj::none);
  });
  auto promise3 = set1.getLocalServer(errorPromise)
      .then([&](kj::Maybe<test::TestInterface::Server&> server) {
    KJ_FAIL_EXPECT("getLocalServer() on error promise should have thrown");
  }, [&](kj::Exception&& e) {
    resolved3 = true;
    KJ_EXPECT(e.getDescription().endsWith("foo"), e.getDescription());
  });

  kj::yield().wait(waitScope);
  kj::yield().wait(waitScope);
  kj::yield().wait(waitScope);
  kj::yield().wait(waitScope);

  EXPECT_FALSE(resolved1);
  EXPECT_FALSE(resolved2);
  EXPECT_FALSE(resolved3);

  KJ_EXPECT(set1.tryGetLocalServerSync(clientPromise) == kj::none);
  KJ_EXPECT(set2.tryGetLocalServerSync(clientPromise) == kj::none);
  KJ_EXPECT(set1.tryGetLocalServerSync(errorPromise) == kj::none);

  paf.fulfiller->fulfill(kj::cp(client1));
  errorPaf.fulfiller->reject(KJ_EXCEPTION(FAILED, "foo"));

  promise1.wait(waitScope);
  promise2.wait(waitScope);
  promise3.wait(waitScope);

  EXPECT_TRUE(resolved1);
  EXPECT_TRUE(resolved2);
  EXPECT_TRUE(resolved3);

  // Now that promises have resolved, tryGetLocalServerSync() succeeds.
  KJ_EXPECT(&KJ_ASSERT_NONNULL(set1.tryGetLocalServerSync(clientPromise)) == &server1);

  // But still doesn't succeed when there isn't a match.
  KJ_EXPECT(set2.tryGetLocalServerSync(clientPromise) == kj::none);

  // And doesn't succeed (nor throw) on an error promise.
  KJ_EXPECT(set1.tryGetLocalServerSync(errorPromise) == kj::none);
}

class TestThisCap final: public test::TestInterface::Server {
public:
  TestThisCap(int& callCount): callCount(callCount) {}
  ~TestThisCap() noexcept(false) { callCount = -1; }

  test::TestInterface::Client getSelf() {
    return thisCap();
  }

protected:
  kj::Promise<void> bar(BarContext context) override {
    ++callCount;
    return kj::READY_NOW;
  }

private:
  int& callCount;
};

TEST(Capability, ThisCap) {
  int callCount = 0;
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  auto server = kj::heap<TestThisCap>(callCount);
  TestThisCap* serverPtr = server;

  test::TestInterface::Client client = kj::mv(server);
  client.barRequest().send().wait(waitScope);
  EXPECT_EQ(1, callCount);

  test::TestInterface::Client client2 = serverPtr->getSelf();
  EXPECT_EQ(1, callCount);
  client2.barRequest().send().wait(waitScope);
  EXPECT_EQ(2, callCount);

  client = nullptr;

  EXPECT_EQ(2, callCount);
  client2.barRequest().send().wait(waitScope);
  EXPECT_EQ(3, callCount);

  client2 = nullptr;

  EXPECT_EQ(-1, callCount);
}

TEST(Capability, TransferCap) {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  MallocMessageBuilder message;
  auto root = message.initRoot<test::TestTransferCap>();

  auto orphan = message.getOrphanage().newOrphan<test::TestTransferCap::Element>();
  auto e = orphan.get();
  e.setText("foo");
  e.setCap(KJ_EXCEPTION(FAILED, "whatever"));

  root.initList(1).adoptWithCaveats(0, kj::mv(orphan));

  // This line used to throw due to capability pointers being incorrectly transferred.
  auto cap = root.getList()[0].getCap();

  cap.whenResolved().then([]() {
    KJ_FAIL_EXPECT("didn't throw?");
  }, [](kj::Exception&&) {
    // success
  }).wait(waitScope);
}

KJ_TEST("promise client keeps queued calls ahead of calls made on its resolution") {
  // Once a promise client's getResolved() returns its resolution, callers may call the resolution
  // directly. Those calls must not overtake calls queued earlier on the promise client, even when
  // the resolution is itself an already-resolved promise client.

  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  test::TestCallOrder::Client target = kj::heap<TestCallOrderImpl>();
  test::TestCallOrder::Client inner = kj::Promise<test::TestCallOrder::Client>(kj::cp(target));
  waitScope.poll();
  KJ_ASSERT(ClientHook::from(kj::cp(inner))->getResolved() != kj::none);

  auto paf = kj::newPromiseAndFulfiller<test::TestCallOrder::Client>();
  test::TestCallOrder::Client outer = kj::mv(paf.promise);
  auto outerHook = ClientHook::from(kj::cp(outer));

  auto queuedCall = outer.getCallSequenceRequest().send();
  paf.fulfiller->fulfill(kj::mv(inner));

  // The resolution has arrived, but no queued call has been forwarded yet.
  auto sameTurnCall = outer.getCallSequenceRequest().send();

  // Make the direct call on the first turn on which the resolution is visible.
  while (outerHook->getResolved() == kj::none) {
    KJ_ASSERT(waitScope.poll(1) == 1);
  }
  kj::Rc<ClientHook> resolution = outerHook.addRef();
  for (;;) {
    KJ_IF_SOME(next, resolution->getResolved()) {
      resolution = next.addRef();
    } else {
      break;
    }
  }
  auto directCall = test::TestCallOrder::Client(kj::mv(resolution))
      .getCallSequenceRequest().send();
  auto laterCall = outer.getCallSequenceRequest().send();

  KJ_EXPECT(queuedCall.wait(waitScope).getN() == 0);
  KJ_EXPECT(sameTurnCall.wait(waitScope).getN() == 1);
  KJ_EXPECT(directCall.wait(waitScope).getN() == 2);
  KJ_EXPECT(laterCall.wait(waitScope).getN() == 3);
}

KJ_TEST("promise client forwards a queued call after the caller drops the client") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  auto paf = kj::newPromiseAndFulfiller<test::TestCallOrder::Client>();
  auto call = [&]() {
    test::TestCallOrder::Client client = kj::mv(paf.promise);
    return client.getCallSequenceRequest().send();
  }();

  paf.fulfiller->fulfill(kj::heap<TestCallOrderImpl>());
  KJ_EXPECT(call.wait(waitScope).getN() == 0);
}

KJ_TEST("promise client doesn't forward a queued call whose promise was dropped") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  auto paf = kj::newPromiseAndFulfiller<test::TestCallOrder::Client>();
  test::TestCallOrder::Client client = kj::mv(paf.promise);

  {
    auto droppedCall = client.getCallSequenceRequest().send();
  }
  auto keptCall = client.getCallSequenceRequest().send();

  paf.fulfiller->fulfill(kj::heap<TestCallOrderImpl>());
  KJ_EXPECT(keptCall.wait(waitScope).getN() == 0);
}

KJ_TEST("promise client resolves a queued call's pipelined cap before forwarding the next call") {
  // When a queued call produces a pipelined capability that is passed to a later queued call on
  // the same promise client, the pipelined capability must already be resolved by the time the
  // later call is forwarded.

  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  int callCount = 0;
  auto leafClient = ClientHook::from(
      test::TestInterface::Client(kj::heap<TestInterfaceImpl>(callCount)));

  class ImmediatePipeline final: public PipelineHook {
  public:
    ImmediatePipeline(kj::Rc<ClientHook> cap): cap(kj::mv(cap)) {}
    kj::Rc<ClientHook> getPipelinedCap(kj::ArrayPtr<const PipelineOp>) override {
      return cap.addRef();
    }
  private:
    kj::Rc<ClientHook> cap;
  };

  class RecordingTarget final: public ClientHook {
  public:
    RecordingTarget(kj::Rc<ClientHook> leaf): leaf(kj::mv(leaf)) {}

    Request<AnyPointer, AnyPointer> newCall(
        uint64_t, uint16_t, kj::Maybe<MessageSize>, CallHints) override {
      KJ_UNIMPLEMENTED();
    }

    VoidPromiseAndPipeline call(
        uint64_t, uint16_t methodId, kj::Rc<CallContextHook> context, CallHints hints) override {
      if (methodId == 5) {  // TestMoreStuff::getHeld
        ++getHeldCount;
        return {
          hints.onlyPromisePipeline ? kj::Promise<void>(kj::NEVER_DONE) : kj::READY_NOW,
          kj::rc<ImmediatePipeline>(leaf.addRef())
        };
      } else {  // TestMoreStuff::callFoo
        auto cap = context->getParams().getAs<test::TestMoreStuff::CallFooParams>().getCap();
        auto hook = ClientHook::from(kj::mv(cap));
        while (true) {
          KJ_IF_SOME(next, hook->getResolved()) {
            hook = next.addRef();
          } else {
            break;
          }
        }
        sawResolvedLeaf = (hook.get() == leaf.get());
        context->getResults(MessageSize { 4, 0 })
            .initAs<test::TestMoreStuff::CallFooResults>().setS("ok");
        return { kj::READY_NOW, kj::none };
      }
    }

    kj::Maybe<ClientHook&> getResolved() override { return kj::none; }
    kj::Maybe<kj::Promise<kj::Rc<ClientHook>>> whenMoreResolved() override { return kj::none; }
    kj::Maybe<int> getFd() override { return kj::none; }

    kj::Rc<ClientHook> leaf;
    uint getHeldCount = 0;
    bool sawResolvedLeaf = false;
  };

  // Chained QueuedClients with sendForPipeline(): the pipelined cap must be resolved before the
  // next queued call is forwarded.
  {
    auto target = kj::rc<RecordingTarget>(leafClient.addRef());
    auto outerPaf = kj::newPromiseAndFulfiller<test::TestMoreStuff::Client>();
    auto innerPaf = kj::newPromiseAndFulfiller<test::TestMoreStuff::Client>();
    test::TestMoreStuff::Client outer = kj::mv(outerPaf.promise);
    test::TestMoreStuff::Client inner = kj::mv(innerPaf.promise);

    auto pipelinedCap = outer.getHeldRequest().sendForPipeline().getCap();
    auto callReq = outer.callFooRequest();
    callReq.setCap(kj::mv(pipelinedCap));
    auto callPromise = callReq.send();

    outerPaf.fulfiller->fulfill(kj::mv(inner));
    innerPaf.fulfiller->fulfill(test::TestMoreStuff::Client(target.addRef()));

    KJ_EXPECT(callPromise.wait(waitScope).getS() == "ok");
    KJ_EXPECT(target->getHeldCount == 1);
    KJ_EXPECT(target->sawResolvedLeaf);
  }

  // Rejecting a promise client with multiple queued pipelined calls still drains the queue and
  // propagates the rejection to whenMoreResolved() before and after settlement.
  {
    auto paf = kj::newPromiseAndFulfiller<test::TestMoreStuff::Client>();
    test::TestMoreStuff::Client client = kj::mv(paf.promise);
    auto hook = ClientHook::from(kj::cp(client));

    auto before = KJ_ASSERT_NONNULL(hook->whenMoreResolved());
    auto call1 = client.getHeldRequest().send();
    auto pipelinedCap = call1.getCap();
    auto call2 = client.getHeldRequest().send();

    paf.fulfiller->reject(KJ_EXCEPTION(FAILED, "queued client rejected"));

    KJ_EXPECT_THROW_MESSAGE("queued client rejected", before.wait(waitScope));
    KJ_EXPECT_THROW_MESSAGE(
        "queued client rejected", KJ_ASSERT_NONNULL(hook->whenMoreResolved()).wait(waitScope));
    KJ_EXPECT_THROW_MESSAGE("queued client rejected", call1.wait(waitScope));
    KJ_EXPECT_THROW_MESSAGE("queued client rejected", call2.wait(waitScope));
    KJ_EXPECT_THROW_MESSAGE("queued client rejected",
        pipelinedCap.fooRequest().send().wait(waitScope));
  }
}

class ForwardingCallOrder final: public test::TestCallOrder::Server {
  // Forwards calls to `target`, and lets callers call `target` directly once `whenShortened`
  // resolves.

public:
  ForwardingCallOrder(test::TestCallOrder::Client target, kj::Promise<void> whenShortened)
      : target(kj::mv(target)), whenShortened(kj::mv(whenShortened)) {}

  kj::Maybe<kj::Promise<Capability::Client>> shortenPath() override {
    return whenShortened.then([this]() -> Capability::Client {
      return target;
    });
  }

  kj::Promise<void> getCallSequence(GetCallSequenceContext context) override {
    ++forwardedCount;
    auto req = target.getCallSequenceRequest();
    req.setExpected(context.getParams().getExpected());
    return req.send().then([context](auto&& response) mutable {
      context.getResults().setN(response.getN());
    });
  }

  uint getForwardedCount() { return forwardedCount; }

private:
  test::TestCallOrder::Client target;
  kj::Promise<void> whenShortened;
  uint forwardedCount = 0;
};

KJ_TEST("local client keeps calls not yet dispatched ahead of calls made on its shorter path") {
  // A local client passes a call to its server on a later turn of the event loop. A call made
  // before the client resolves to a shorter path, but not yet passed to the server, reaches the
  // shorter path through the server. Calls made after the client resolves, directly or through
  // the client, must not overtake it.

  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  test::TestCallOrder::Client target = kj::heap<TestCallOrderImpl>();
  auto paf = kj::newPromiseAndFulfiller<void>();
  auto ownServer = kj::heap<ForwardingCallOrder>(target, kj::mv(paf.promise));
  auto& server = *ownServer;
  test::TestCallOrder::Client client = kj::mv(ownServer);
  auto hook = ClientHook::from(kj::cp(client));

  auto earlyCall = client.getCallSequenceRequest().send();
  paf.fulfiller->fulfill();

  // Make the later calls on the first turn on which the resolution is visible, before the server
  // has received the early call.
  while (hook->getResolved() == kj::none) {
    KJ_ASSERT(waitScope.poll(1) == 1);
  }
  KJ_ASSERT(server.getForwardedCount() == 0);

  auto directCall = test::TestCallOrder::Client(KJ_ASSERT_NONNULL(hook->getResolved()).addRef())
      .getCallSequenceRequest().send();
  auto laterCall = client.getCallSequenceRequest().send();

  KJ_EXPECT(earlyCall.wait(waitScope).getN() == 0);
  KJ_EXPECT(directCall.wait(waitScope).getN() == 1);
  KJ_EXPECT(laterCall.wait(waitScope).getN() == 2);
  KJ_EXPECT(server.getForwardedCount() == 1);
}

class RecordingStreaming final: public test::TestStreaming::Server {
  // Records the values streamed to doStreamI(), in the order they arrive.

public:
  kj::Vector<uint> received;

  kj::Promise<void> doStreamI(DoStreamIContext context) override {
    received.add(context.getParams().getI());
    return kj::READY_NOW;
  }
};

class GatedForwardingStreaming final: public test::TestStreaming::Server {
  // Forwards each doStreamI() to `target` once the test releases it, and lets callers call
  // `target` directly once `whenShortened` resolves.

public:
  GatedForwardingStreaming(test::TestStreaming::Client target, kj::Promise<void> whenShortened)
      : target(kj::mv(target)), whenShortened(kj::mv(whenShortened)) {}

  kj::Maybe<kj::Promise<Capability::Client>> shortenPath() override {
    return whenShortened.then([this]() -> Capability::Client {
      return target;
    });
  }

  kj::Promise<void> doStreamI(DoStreamIContext context) override {
    auto paf = kj::newPromiseAndFulfiller<void>();
    gates.add(kj::mv(paf.fulfiller));
    return paf.promise.then([this, i = context.getParams().getI()]() {
      auto req = target.doStreamIRequest();
      req.setI(i);
      return req.send();
    });
  }

  kj::Vector<kj::Own<kj::PromiseFulfiller<void>>> gates;

private:
  test::TestStreaming::Client target;
  kj::Promise<void> whenShortened;
};

KJ_TEST("local client keeps calls not yet dispatched behind a blocked stream ahead of its shorter "
        "path") {
  // Like the above, but a streaming call is blocking when the client resolves, so the early calls
  // will join the stream queue once they're dispatched. Calls made on the shorter path must wait
  // for all of them, not just for the calls that were already queued.

  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  auto ownTarget = kj::heap<RecordingStreaming>();
  auto& target = *ownTarget;
  test::TestStreaming::Client targetClient = kj::mv(ownTarget);
  auto paf = kj::newPromiseAndFulfiller<void>();
  auto ownServer = kj::heap<GatedForwardingStreaming>(targetClient, kj::mv(paf.promise));
  auto& server = *ownServer;
  test::TestStreaming::Client client = kj::mv(ownServer);
  auto hook = ClientHook::from(kj::cp(client));

  auto send = [](test::TestStreaming::Client& cap, uint i) {
    auto req = cap.doStreamIRequest();
    req.setI(i);
    return req.send();
  };

  // The first call blocks the stream.
  auto call1 = send(client, 1);
  waitScope.poll();
  KJ_ASSERT(server.gates.size() == 1);

  // The next two aren't dispatched yet when the client resolves.
  auto call2 = send(client, 2);
  auto call3 = send(client, 3);
  paf.fulfiller->fulfill();
  while (hook->getResolved() == kj::none) {
    KJ_ASSERT(waitScope.poll(1) == 1);
  }
  KJ_ASSERT(server.gates.size() == 1);

  auto shorter = test::TestStreaming::Client(KJ_ASSERT_NONNULL(hook->getResolved()).addRef());
  auto call4 = send(shorter, 4);

  for (uint i = 0; i < 3; i++) {
    waitScope.poll();
    KJ_ASSERT(server.gates.size() == i + 1);
    server.gates[i]->fulfill();
  }
  call1.wait(waitScope);
  call2.wait(waitScope);
  call3.wait(waitScope);
  call4.wait(waitScope);

  KJ_EXPECT(target.received.asPtr() == kj::arr(1u, 2u, 3u, 4u).asPtr());
}

KJ_TEST("local client and its embargoed resolution can be dropped before the embargo lifts") {
  // When a local client resolves while a call waits to be dispatched, it resolves to a promise
  // client that embargoes calls. If the call is canceled and every reference to the client is
  // dropped, the embargo must not be what destroys them.

  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  test::TestCallOrder::Client target = kj::heap<TestCallOrderImpl>();
  auto paf = kj::newPromiseAndFulfiller<void>();
  test::TestCallOrder::Client client =
      kj::heap<ForwardingCallOrder>(target, kj::mv(paf.promise));
  auto hook = ClientHook::from(kj::cp(client));

  auto earlyCall = client.getCallSequenceRequest().send();
  paf.fulfiller->fulfill();
  while (hook->getResolved() == kj::none) {
    KJ_ASSERT(waitScope.poll(1) == 1);
  }

  { auto drop = kj::mv(earlyCall); }
  client = nullptr;
  hook = nullptr;
  waitScope.poll();

  KJ_EXPECT(target.getCallSequenceRequest().send().wait(waitScope).getN() == 0);
}

KJ_TEST("local client's embargoed resolution works after the local client is destroyed") {
  // Like the above, but a caller keeps the promise client the local client resolved to. The
  // local client is destroyed before the embargo lifts, so the embargo must not reach it, and
  // calls through the promise client must still reach the shorter path.

  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  test::TestCallOrder::Client target = kj::heap<TestCallOrderImpl>();
  auto paf = kj::newPromiseAndFulfiller<void>();
  test::TestCallOrder::Client client =
      kj::heap<ForwardingCallOrder>(target, kj::mv(paf.promise));
  auto hook = ClientHook::from(kj::cp(client));

  auto earlyCall = client.getCallSequenceRequest().send();
  paf.fulfiller->fulfill();
  while (hook->getResolved() == kj::none) {
    KJ_ASSERT(waitScope.poll(1) == 1);
  }

  test::TestCallOrder::Client resolved(KJ_ASSERT_NONNULL(hook->getResolved()).addRef());
  { auto drop = kj::mv(earlyCall); }
  client = nullptr;
  hook = nullptr;

  KJ_EXPECT(resolved.getCallSequenceRequest().send().wait(waitScope).getN() == 0);
}

KJ_TEST("Promise<RemotePromise<T>> automatically reduces to RemotePromise<T>") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  int callCount = 0;
  test::TestInterface::Client client(kj::heap<TestInterfaceImpl>(callCount));

  RemotePromise<test::TestInterface::FooResults> promise = kj::evalLater([&]() {
    auto request = client.fooRequest();
    request.setI(123);
    request.setJ(true);
    return request.send();
  });

  EXPECT_EQ(0, callCount);
  auto response = promise.wait(waitScope);
  EXPECT_EQ("foo", response.getX());
  EXPECT_EQ(1, callCount);
}

KJ_TEST("Promise<RemotePromise<T>> automatically reduces to RemotePromise<T> with pipelining") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  int callCount = 0;
  int chainedCallCount = 0;
  test::TestPipeline::Client client(kj::heap<TestPipelineImpl>(callCount));

  auto promise = kj::evalLater([&]() {
    auto request = client.getCapRequest();
    request.setN(234);
    request.setInCap(test::TestInterface::Client(kj::heap<TestInterfaceImpl>(chainedCallCount)));
    return request.send();
  });

  auto parts = kj::mv(promise).releaseParts();
  auto pipelineRequest = parts.pipeline.getOutBox().getCap().fooRequest();
  pipelineRequest.setI(321);
  auto pipelinePromise = pipelineRequest.send();

  EXPECT_EQ(0, callCount);
  EXPECT_EQ(0, chainedCallCount);

  auto originalResponse = parts.promise.wait(waitScope);
  EXPECT_EQ("bar", originalResponse.getS());

  auto response = pipelinePromise.wait(waitScope);
  EXPECT_EQ("bar", response.getX());

  EXPECT_EQ(2, callCount);
  EXPECT_EQ(1, chainedCallCount);
}

KJ_TEST("clone() with caps") {
  int dummy = 0;
  MallocMessageBuilder builder(2048);
  auto root = builder.getRoot<AnyPointer>().initAs<List<test::TestInterface>>(3);
  root.set(0, kj::heap<TestInterfaceImpl>(dummy));
  root.set(1, kj::heap<TestInterfaceImpl>(dummy));
  root.set(2, kj::heap<TestInterfaceImpl>(dummy));

  auto copyPtr = clone(root.asReader());
  auto& copy = *copyPtr;

  KJ_ASSERT(copy.size() == 3);
  KJ_EXPECT(ClientHook::from(copy[0]).get() == ClientHook::from(root[0]).get());
  KJ_EXPECT(ClientHook::from(copy[1]).get() == ClientHook::from(root[1]).get());
  KJ_EXPECT(ClientHook::from(copy[2]).get() == ClientHook::from(root[2]).get());

  KJ_EXPECT(ClientHook::from(copy[0]).get() != ClientHook::from(root[1]).get());
  KJ_EXPECT(ClientHook::from(copy[1]).get() != ClientHook::from(root[2]).get());
  KJ_EXPECT(ClientHook::from(copy[2]).get() != ClientHook::from(root[0]).get());
}

KJ_TEST("Streaming calls block subsequent calls") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  auto ownServer = kj::heap<TestStreamingImpl>();
  auto& server = *ownServer;
  test::TestStreaming::Client cap = kj::mv(ownServer);

  kj::Promise<void> promise1 = nullptr, promise2 = nullptr, promise3 = nullptr;

  {
    auto req = cap.doStreamIRequest();
    req.setI(123);
    promise1 = req.send();
  }

  {
    auto req = cap.doStreamJRequest();
    req.setJ(321);
    promise2 = req.send();
  }

  {
    auto req = cap.doStreamIRequest();
    req.setI(456);
    promise3 = req.send();
  }

  auto promise4 = cap.finishStreamRequest().send();

  KJ_EXPECT(server.iSum == 0);
  KJ_EXPECT(server.jSum == 0);

  KJ_EXPECT(!promise1.poll(waitScope));
  KJ_EXPECT(!promise2.poll(waitScope));
  KJ_EXPECT(!promise3.poll(waitScope));
  KJ_EXPECT(!promise4.poll(waitScope));

  KJ_EXPECT(server.iSum == 123);
  KJ_EXPECT(server.jSum == 0);

  KJ_ASSERT_NONNULL(server.fulfiller)->fulfill();

  KJ_EXPECT(promise1.poll(waitScope));
  KJ_EXPECT(!promise2.poll(waitScope));
  KJ_EXPECT(!promise3.poll(waitScope));
  KJ_EXPECT(!promise4.poll(waitScope));

  KJ_EXPECT(server.iSum == 123);
  KJ_EXPECT(server.jSum == 321);

  KJ_ASSERT_NONNULL(server.fulfiller)->fulfill();

  KJ_EXPECT(promise1.poll(waitScope));
  KJ_EXPECT(promise2.poll(waitScope));
  KJ_EXPECT(!promise3.poll(waitScope));
  KJ_EXPECT(!promise4.poll(waitScope));

  KJ_EXPECT(server.iSum == 579);
  KJ_EXPECT(server.jSum == 321);

  KJ_ASSERT_NONNULL(server.fulfiller)->fulfill();

  KJ_EXPECT(promise1.poll(waitScope));
  KJ_EXPECT(promise2.poll(waitScope));
  KJ_EXPECT(promise3.poll(waitScope));
  KJ_EXPECT(promise4.poll(waitScope));

  auto result = promise4.wait(waitScope);
  KJ_EXPECT(result.getTotalI() == 579);
  KJ_EXPECT(result.getTotalJ() == 321);
}

KJ_TEST("Streaming calls can be canceled") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  auto ownServer = kj::heap<TestStreamingImpl>();
  auto& server = *ownServer;
  test::TestStreaming::Client cap = kj::mv(ownServer);

  kj::Promise<void> promise1 = nullptr, promise2 = nullptr, promise3 = nullptr;

  {
    auto req = cap.doStreamIRequest();
    req.setI(123);
    promise1 = req.send();
  }

  {
    auto req = cap.doStreamJRequest();
    req.setJ(321);
    promise2 = req.send();
  }

  {
    auto req = cap.doStreamIRequest();
    req.setI(456);
    promise3 = req.send();
  }

  auto promise4 = cap.finishStreamRequest().send();

  // Cancel the doStreamJ() request.
  promise2 = nullptr;

  KJ_EXPECT(server.iSum == 0);
  KJ_EXPECT(server.jSum == 0);

  KJ_EXPECT(!promise4.poll(waitScope));

  KJ_EXPECT(server.iSum == 123);
  KJ_EXPECT(server.jSum == 0);

  KJ_ASSERT_NONNULL(server.fulfiller)->fulfill();

  KJ_EXPECT(!promise4.poll(waitScope));

  // The call to doStreamJ() was canceled, so the next call to doStreamI() happens immediately.
  KJ_EXPECT(server.iSum == 579);
  KJ_EXPECT(server.jSum == 0);

  KJ_ASSERT_NONNULL(server.fulfiller)->fulfill();

  KJ_EXPECT(promise4.poll(waitScope));

  auto result = promise4.wait(waitScope);
  KJ_EXPECT(result.getTotalI() == 579);
  KJ_EXPECT(result.getTotalJ() == 0);
}

KJ_TEST("Streaming call throwing cascades to following calls") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  auto ownServer = kj::heap<TestStreamingImpl>();
  auto& server = *ownServer;
  test::TestStreaming::Client cap = kj::mv(ownServer);

  server.jShouldThrow = true;

  kj::Promise<void> promise1 = nullptr, promise2 = nullptr, promise3 = nullptr;

  {
    auto req = cap.doStreamIRequest();
    req.setI(123);
    promise1 = req.send();
  }

  {
    auto req = cap.doStreamJRequest();
    req.setJ(321);
    promise2 = req.send();
  }

  {
    auto req = cap.doStreamIRequest();
    req.setI(456);
    promise3 = req.send();
  }

  auto promise4 = cap.finishStreamRequest().send();

  KJ_EXPECT(server.iSum == 0);
  KJ_EXPECT(server.jSum == 0);

  KJ_EXPECT(!promise1.poll(waitScope));
  KJ_EXPECT(!promise2.poll(waitScope));
  KJ_EXPECT(!promise3.poll(waitScope));
  KJ_EXPECT(!promise4.poll(waitScope));

  KJ_EXPECT(server.iSum == 123);
  KJ_EXPECT(server.jSum == 0);

  KJ_ASSERT_NONNULL(server.fulfiller)->fulfill();

  KJ_EXPECT(promise1.poll(waitScope));
  KJ_EXPECT(promise2.poll(waitScope));
  KJ_EXPECT(promise3.poll(waitScope));
  KJ_EXPECT(promise4.poll(waitScope));

  KJ_EXPECT(server.iSum == 123);
  KJ_EXPECT(server.jSum == 321);

  KJ_EXPECT_THROW_MESSAGE("throw requested", promise2.wait(waitScope));
  KJ_EXPECT_THROW_MESSAGE("throw requested", promise3.wait(waitScope));
  KJ_EXPECT_THROW_MESSAGE("throw requested", promise4.ignoreResult().wait(waitScope));
}

KJ_TEST("Canceling an in-flight streaming call breaks subsequent calls") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  auto ownServer = kj::heap<TestStreamingImpl>();
  auto& server = *ownServer;
  test::TestStreaming::Client cap = kj::mv(ownServer);

  kj::Promise<void> promise1 = nullptr, promise2 = nullptr, promise3 = nullptr;

  {
    auto req = cap.doStreamIRequest();
    req.setI(123);
    promise1 = req.send();
  }

  {
    auto req = cap.doStreamJRequest();
    req.setJ(321);
    promise2 = req.send();
  }

  {
    auto req = cap.doStreamIRequest();
    req.setI(456);
    promise3 = req.send();
  }

  auto promise4 = cap.finishStreamRequest().send();

  KJ_EXPECT(!promise1.poll(waitScope));
  KJ_EXPECT(!promise2.poll(waitScope));
  KJ_EXPECT(!promise3.poll(waitScope));
  KJ_EXPECT(!promise4.poll(waitScope));

  KJ_EXPECT(server.iSum == 123);
  KJ_EXPECT(server.jSum == 0);

  // Cancel the in-flight streaming call. Because it was already dispatched to the server, canceling
  // it leaves the stream broken rather than dispatching queued calls behind it.
  promise1 = nullptr;

  KJ_EXPECT(promise2.poll(waitScope));
  KJ_EXPECT(promise3.poll(waitScope));
  KJ_EXPECT(promise4.poll(waitScope));

  KJ_EXPECT(server.iSum == 123);
  KJ_EXPECT(server.jSum == 0);

  KJ_EXPECT_THROW(DISCONNECTED, promise2.wait(waitScope));
  KJ_EXPECT_THROW(DISCONNECTED, promise3.wait(waitScope));
  KJ_EXPECT_THROW(DISCONNECTED, promise4.ignoreResult().wait(waitScope));

  // Later calls made after cancellation must also fail without reaching the server.
  auto req5 = cap.doStreamIRequest();
  req5.setI(789);
  KJ_EXPECT_THROW(DISCONNECTED, req5.send().wait(waitScope));
  KJ_EXPECT_THROW(DISCONNECTED, cap.finishStreamRequest().send().ignoreResult().wait(waitScope));
  KJ_EXPECT(server.iSum == 123);
}

KJ_TEST("Canceling an uncancelable streaming call keeps blocking until completion") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  class UncancelableTestStreamingImpl final: public test::TestStreaming::Server {
  public:
    TestStreamingImpl inner;

    DispatchCallResult dispatchCall(
        uint64_t interfaceId, uint16_t methodId,
        CallContext<AnyPointer, AnyPointer> context) override {
      auto result = inner.dispatchCall(interfaceId, methodId, context);
      result.allowCancellation = false;
      return result;
    }
  };

  {
    auto ownServer = kj::heap<UncancelableTestStreamingImpl>();
    auto& server = ownServer->inner;
    test::TestStreaming::Client cap = kj::mv(ownServer);

    auto req1 = cap.doStreamIRequest();
    req1.setI(123);
    auto promise1 = req1.send();

    auto req2 = cap.doStreamJRequest();
    req2.setJ(321);
    auto promise2 = req2.send();

    auto promise3 = cap.finishStreamRequest().send();

    KJ_EXPECT(!promise1.poll(waitScope));
    KJ_EXPECT(!promise2.poll(waitScope));
    KJ_EXPECT(!promise3.poll(waitScope));
    KJ_EXPECT(server.iSum == 123);
    KJ_EXPECT(server.jSum == 0);

    // Dropping the caller's promise for an uncancelable streaming call must not unblock
    // subsequent calls while the server call is still running.
    promise1 = nullptr;

    KJ_EXPECT(!promise2.poll(waitScope));
    KJ_EXPECT(!promise3.poll(waitScope));
    KJ_EXPECT(server.jSum == 0);

    KJ_ASSERT_NONNULL(server.fulfiller)->fulfill();

    KJ_EXPECT(!promise2.poll(waitScope));
    KJ_EXPECT(server.jSum == 321);

    KJ_ASSERT_NONNULL(server.fulfiller)->fulfill();

    promise2.wait(waitScope);
    auto result = promise3.wait(waitScope);
    KJ_EXPECT(result.getTotalI() == 123);
    KJ_EXPECT(result.getTotalJ() == 321);
  }

  {
    auto ownServer = kj::heap<UncancelableTestStreamingImpl>();
    auto& server = ownServer->inner;
    test::TestStreaming::Client cap = kj::mv(ownServer);

    auto req1 = cap.doStreamIRequest();
    req1.setI(10);
    auto promise1 = req1.send();

    auto req2 = cap.doStreamIRequest();
    req2.setI(20);
    auto promise2 = req2.send();

    auto promise3 = cap.finishStreamRequest().send();

    KJ_EXPECT(!promise1.poll(waitScope));
    KJ_EXPECT(server.iSum == 10);

    // Drop the caller's promise, then have the still-running server call fail.
    promise1 = nullptr;

    KJ_EXPECT(!promise2.poll(waitScope));
    KJ_ASSERT_NONNULL(server.fulfiller)->reject(KJ_EXCEPTION(FAILED, "boom"));

    KJ_EXPECT_THROW_MESSAGE("boom", promise2.wait(waitScope));
    KJ_EXPECT_THROW_MESSAGE("boom", promise3.ignoreResult().wait(waitScope));
    KJ_EXPECT(server.iSum == 10);
  }
}

KJ_TEST("Revoking a server with an in-flight streaming call preserves the revocation error") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  TestStreamingImpl server;
  RevocableServer<test::TestStreaming> revocable(server);
  auto cap = revocable.getClient();

  auto req1 = cap.doStreamIRequest();
  req1.setI(123);
  auto promise1 = req1.send();

  auto req2 = cap.doStreamJRequest();
  req2.setJ(321);
  auto promise2 = req2.send();

  auto promise3 = cap.finishStreamRequest().send();

  KJ_EXPECT(!promise1.poll(waitScope));
  KJ_EXPECT(!promise2.poll(waitScope));
  KJ_EXPECT(server.iSum == 123);
  KJ_EXPECT(server.jSum == 0);

  // Revoke and immediately drop the in-flight call's promise before polling. The queued calls must
  // receive the revocation exception, not a cancellation exception.
  revocable.revoke(KJ_EXCEPTION(FAILED, "custom revoke"));
  promise1 = nullptr;

  KJ_EXPECT_THROW_MESSAGE("custom revoke", promise2.wait(waitScope));
  KJ_EXPECT_THROW_MESSAGE("custom revoke", promise3.ignoreResult().wait(waitScope));
  KJ_EXPECT(server.jSum == 0);
}

KJ_TEST("RevocableServer") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  class ServerImpl: public test::TestMembrane::Server {
  public:
    kj::Promise<void> waitForever(WaitForeverContext context) override {
      return kj::NEVER_DONE;
    }
  };

  ServerImpl server;

  RevocableServer<test::TestMembrane> revocable(server);
  KJ_EXPECT(!revocable.isInUse());

  {
    auto client = revocable.getClient();
    KJ_EXPECT(revocable.isInUse());
  }
  KJ_EXPECT(!revocable.isInUse());

  auto promise = revocable.getClient().waitForeverRequest().send();
  KJ_EXPECT(revocable.isInUse());
  KJ_EXPECT(!promise.poll(waitScope));
  KJ_EXPECT(revocable.isInUse());

  revocable.revoke();

  KJ_EXPECT(revocable.isInUse());

  KJ_EXPECT_THROW_MESSAGE(
      "capability was revoked",
      promise.ignoreResult().wait(waitScope));

  KJ_EXPECT(!revocable.isInUse());

  KJ_EXPECT_THROW_MESSAGE(
      "capability was revoked",
      revocable.getClient().waitForeverRequest().sendIgnoringResult().wait(waitScope));

  KJ_EXPECT(!revocable.isInUse());
}

KJ_TEST("servers can be refcounted") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  class ServerImpl final: public test::TestInterface::Server, public kj::Refcounted {
  public:
    uint callCount = 0;
    ClientHook* lastThisCap = nullptr;

    kj::Promise<void> foo(FooContext context) override {
      ++callCount;
      lastThisCap = ClientHook::from(thisCap()).get();
      return kj::READY_NOW;
    }
  };

  auto server = kj::refcounted<ServerImpl>();

  {
    test::TestInterface::Client client1(kj::addRef(*server));
    test::TestInterface::Client client2(kj::addRef(*server));

    KJ_EXPECT(ClientHook::from(client1).get() == ClientHook::from(client2).get());

    client1.fooRequest().send().wait(waitScope);
    client2.fooRequest().send().wait(waitScope);

    KJ_EXPECT(server->callCount == 2);
    KJ_EXPECT(server->lastThisCap == ClientHook::from(client2).get());

    KJ_EXPECT_THROW_MESSAGE(
        "can't create revocable Client for Server that already has Clients pointing at it", {
      RevocableServer<test::TestInterface> revocable(*server);
    });
  }

  {
    RevocableServer<test::TestInterface> revocable(*server);

    auto client = revocable.getClient();

    server->lastThisCap = nullptr;
    client.fooRequest().send().wait(waitScope);

    KJ_EXPECT(server->callCount == 3);
    KJ_EXPECT(server->lastThisCap == ClientHook::from(client).get());

    KJ_EXPECT_THROW_MESSAGE(
        "can't create additional Clients for a Server whose existing Client is revocable", {
      test::TestInterface::Client strongClient(kj::addRef(*server));
    });
  }
}

KJ_TEST("CapTableReader::size() across cap table implementations") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  int callCount = 0;
  auto makeClient = [&]() -> test::TestInterface::Client {
    return kj::heap<TestInterfaceImpl>(callCount);
  };

  // DummyCapTableReader (default cap table on an unimbued MessageReader).
  {
    MallocMessageBuilder emptyMsg;
    emptyMsg.initRoot<AnyPointer>();
    SegmentArrayMessageReader reader(emptyMsg.getSegmentsForOutput());
    auto ptr = PointerHelpers<AnyPointer>::getInternalReader(reader.getRoot<AnyPointer>());
    KJ_ASSERT(ptr.getCapTable() != nullptr);
    KJ_EXPECT(ptr.getCapTable()->size() == 0);
  }

  // BuilderArena::LocalCapTable (default cap table on an unimbued MessageBuilder).
  {
    MallocMessageBuilder builder;
    auto root = builder.initRoot<AnyPointer>();
    auto ptrBuilder = PointerHelpers<AnyPointer>::getInternalBuilder(kj::mv(root));
    auto* capTable = ptrBuilder.getCapTable();
    KJ_ASSERT(capTable != nullptr);
    KJ_EXPECT(capTable->size() == 0);

    auto capList = builder.getRoot<AnyPointer>().initAs<List<test::TestInterface>>(2);
    capList.set(0, makeClient());
    KJ_EXPECT(capTable->size() == 1);
    capList.set(1, makeClient());
    KJ_EXPECT(capTable->size() == 2);

    // Dropping a cap clears the slot without shrinking the table.
    capList.set(0, nullptr);
    KJ_EXPECT(capTable->size() == 2);
    KJ_EXPECT(capTable->extractCap(0) == kj::none);
    KJ_EXPECT(capTable->extractCap(1) != kj::none);
    KJ_EXPECT(capTable->extractCap(2) == kj::none);

    // PointerReader from the same builder sees the same LocalCapTable.
    auto ptrReader = PointerHelpers<AnyPointer>::getInternalReader(
        builder.getRoot<AnyPointer>().asReader());
    KJ_ASSERT(ptrReader.getCapTable() != nullptr);
    KJ_EXPECT(ptrReader.getCapTable()->size() == 2);
  }

  // BuilderCapabilityTable.
  {
    MallocMessageBuilder builder;
    BuilderCapabilityTable capTable;
    auto root = capTable.imbue(builder.initRoot<AnyPointer>());
    auto* tablePtr = PointerHelpers<AnyPointer>::getInternalBuilder(
        AnyPointer::Builder(root)).getCapTable();
    KJ_ASSERT(tablePtr != nullptr);
    KJ_EXPECT(tablePtr->size() == 0);

    auto capList = root.initAs<List<test::TestInterface>>(2);
    capList.set(0, makeClient());
    KJ_EXPECT(tablePtr->size() == 1);
    capList.set(1, makeClient());
    KJ_EXPECT(tablePtr->size() == 2);

    capList.set(0, nullptr);
    KJ_EXPECT(tablePtr->size() == 2);
    KJ_EXPECT(tablePtr->extractCap(0) == kj::none);
    KJ_EXPECT(tablePtr->extractCap(1) != kj::none);
    KJ_EXPECT(tablePtr->extractCap(2) == kj::none);
  }

  // ReaderCapabilityTable (empty and non-empty with gaps).
  {
    MallocMessageBuilder msg;
    msg.initRoot<AnyPointer>();
    SegmentArrayMessageReader reader(msg.getSegmentsForOutput());

    ReaderCapabilityTable emptyTable(nullptr);
    auto emptyRoot = emptyTable.imbue(reader.getRoot<AnyPointer>());
    auto emptyPtr = PointerHelpers<AnyPointer>::getInternalReader(emptyRoot);
    KJ_ASSERT(emptyPtr.getCapTable() != nullptr);
    KJ_EXPECT(emptyPtr.getCapTable()->size() == 0);

    auto caps = kj::heapArray<kj::Maybe<kj::Rc<ClientHook>>>(3);
    caps[0] = ClientHook::from(makeClient());
    caps[1] = kj::none;
    caps[2] = ClientHook::from(makeClient());
    ReaderCapabilityTable populatedTable(kj::mv(caps));
    auto populatedRoot = populatedTable.imbue(reader.getRoot<AnyPointer>());
    auto populatedPtr = PointerHelpers<AnyPointer>::getInternalReader(populatedRoot);
    KJ_ASSERT(populatedPtr.getCapTable() != nullptr);
    KJ_EXPECT(populatedPtr.getCapTable()->size() == 3);
    KJ_EXPECT(populatedPtr.getCapTable()->extractCap(0) != kj::none);
    KJ_EXPECT(populatedPtr.getCapTable()->extractCap(1) == kj::none);
    KJ_EXPECT(populatedPtr.getCapTable()->extractCap(2) != kj::none);
    KJ_EXPECT(populatedPtr.getCapTable()->extractCap(3) == kj::none);
  }
}

}  // namespace
}  // namespace _
}  // namespace capnp
