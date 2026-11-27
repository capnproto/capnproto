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

#define CAPNP_TESTING_CAPNP 1

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

// Includes just for need SOL_SOCKET and SO_SNDBUF
#if _WIN32
#include <kj/win32-api-version.h>
#endif

#include "rpc-twoparty.h"
#include "test-util.h"
#include <capnp/rpc.capnp.h>
#include <kj/debug.h>
#include <kj/thread.h>
#include <kj/compat/gtest.h>
#include <kj/miniposix.h>

#include <atomic>

#if _WIN32
#include <winsock2.h>
#include <mswsock.h>
#include <kj/windows-sanity.h>
#else
#include <sys/socket.h>
#include <sys/stat.h>
#endif

// TODO(cleanup): Auto-generate stringification functions for union discriminants.
namespace capnp {
namespace rpc {
inline kj::String KJ_STRINGIFY(Message::Which which) {
  return kj::str(static_cast<uint16_t>(which));
}
}  // namespace rpc
}  // namespace capnp

namespace capnp {
namespace _ {
namespace {

class TestMonotonicClock final: public kj::MonotonicClock {
public:
  kj::TimePoint now() const override {
    return time;
  }

  void reset() { time = kj::systemCoarseMonotonicClock().now(); }
  void increment(kj::Duration d) { time += d; }
private:
  kj::TimePoint time = kj::systemCoarseMonotonicClock().now();
};

kj::AsyncIoProvider::PipeThread runServer(kj::AsyncIoProvider& ioProvider,
                                          int& callCount, int& handleCount) {
  return ioProvider.newPipeThread(
      [&callCount, &handleCount](
       kj::AsyncIoProvider& ioProvider, kj::AsyncIoStream& stream, kj::WaitScope& waitScope) {
    TwoPartyVatNetwork network(stream, rpc::twoparty::Side::SERVER);
    auto server = makeRpcServer(network, kj::heap<TestInterfaceImpl>(callCount, handleCount));
    network.onDisconnect().wait(waitScope);
  });
}

class AtomicHandleImpl final: public test::TestHandle::Server {
public:
  AtomicHandleImpl(std::atomic<int>& count): count(count) { ++count; }
  ~AtomicHandleImpl() noexcept(false) { --count; }

private:
  std::atomic<int>& count;
};

class ReleaseMoreStuffImpl final: public test::TestMoreStuff::Server {
public:
  ReleaseMoreStuffImpl(std::atomic<int>& handleCount): handleCount(handleCount) {}

  kj::Promise<void> getHandle(GetHandleContext context) override {
    context.getResults().setHandle(kj::heap<AtomicHandleImpl>(handleCount));
    return kj::READY_NOW;
  }

private:
  std::atomic<int>& handleCount;
};

class ReleaseTestInterfaceImpl final: public test::TestInterface::Server {
public:
  ReleaseTestInterfaceImpl(std::atomic<int>& handleCount): handleCount(handleCount) {}

  kj::Promise<void> getTestMoreStuff(GetTestMoreStuffContext context) override {
    context.getResults().setCap(kj::heap<ReleaseMoreStuffImpl>(handleCount));
    return kj::READY_NOW;
  }

private:
  std::atomic<int>& handleCount;
};

// Starts a dedicated server thread for the capability-release test. Unlike runServer(), this
// server exposes only the methods needed by that test and its only cross-thread side effect is to
// atomically update handleCount as TestHandle capabilities are created and destroyed. The returned
// PipeThread owns the thread and the client end of the pipe; the server runs until that pipe is
// disconnected.
kj::AsyncIoProvider::PipeThread runHandleReleaseServer(
    kj::AsyncIoProvider& ioProvider, std::atomic<int>& handleCount) {
  return ioProvider.newPipeThread(
      [&handleCount](
       kj::AsyncIoProvider& ioProvider, kj::AsyncIoStream& stream, kj::WaitScope& waitScope) {
    TwoPartyVatNetwork network(stream, rpc::twoparty::Side::SERVER);
    auto server = makeRpcServer(network, kj::heap<ReleaseTestInterfaceImpl>(handleCount));
    network.onDisconnect().wait(waitScope);
  });
}

test::TestInterface::Client getBootstrap(RpcSystem<rpc::twoparty::VatId>& client,
                                         rpc::twoparty::Side side) {
  // Create the VatId.
  MallocMessageBuilder hostIdMessage(8);
  auto hostId = hostIdMessage.initRoot<rpc::twoparty::VatId>();
  hostId.setSide(side);

  // Connect to the remote capability.
  return client.bootstrap(hostId).castAs<test::TestInterface>();
}

TEST(TwoPartyNetwork, Basic) {
  auto ioContext = kj::setupAsyncIo();
  TestMonotonicClock clock;
  int callCount = 0;
  int handleCount = 0;

  auto serverThread = runServer(*ioContext.provider, callCount, handleCount);
  TwoPartyVatNetwork network(*serverThread.pipe, rpc::twoparty::Side::CLIENT, capnp::ReaderOptions(), clock);
  auto rpcClient = makeRpcClient(network);

  KJ_EXPECT(network.getCurrentQueueCount() == 0);
  KJ_EXPECT(network.getCurrentQueueSize() == 0);
  KJ_EXPECT(network.getOutgoingMessageWaitTime() == 0 * kj::SECONDS);

  // Request the particular capability from the server.
  auto client = getBootstrap(rpcClient, rpc::twoparty::Side::SERVER);
  clock.increment(1 * kj::SECONDS);

  KJ_EXPECT(network.getCurrentQueueCount() == 1);
  KJ_EXPECT(network.getCurrentQueueSize() % sizeof(word) == 0);
  KJ_EXPECT(network.getCurrentQueueSize() > 0);
  KJ_EXPECT(network.getOutgoingMessageWaitTime() == 1 * kj::SECONDS);
  size_t oldSize = network.getCurrentQueueSize();

  // Use the capability.
  auto request1 = client.fooRequest();
  request1.setI(123);
  request1.setJ(true);
  auto promise1 = request1.send();

  KJ_EXPECT(network.getCurrentQueueCount() == 2);
  KJ_EXPECT(network.getCurrentQueueSize() % sizeof(word) == 0);
  KJ_EXPECT(network.getCurrentQueueSize() > oldSize);
  KJ_EXPECT(network.getOutgoingMessageWaitTime() == 1 * kj::SECONDS);
  oldSize = network.getCurrentQueueSize();

  auto request2 = client.bazRequest();
  initTestMessage(request2.initS());
  auto promise2 = request2.send();

  KJ_EXPECT(network.getCurrentQueueCount() == 3);
  KJ_EXPECT(network.getCurrentQueueSize() % sizeof(word) == 0);
  KJ_EXPECT(network.getCurrentQueueSize() > oldSize);
  oldSize = network.getCurrentQueueSize();

  clock.increment(1 * kj::SECONDS);

  bool barFailed = false;
  auto request3 = client.barRequest();
  auto promise3 = request3.send().then(
      [](Response<test::TestInterface::BarResults>&& response) {
        ADD_FAILURE() << "Expected bar() call to fail.";
      }, [&](kj::Exception&& e) {
        barFailed = true;
      });

  EXPECT_EQ(0, callCount);

  KJ_EXPECT(network.getCurrentQueueCount() == 4);
  KJ_EXPECT(network.getCurrentQueueSize() % sizeof(word) == 0);
  KJ_EXPECT(network.getCurrentQueueSize() > oldSize);
  // Oldest message is now 2 seconds old
  KJ_EXPECT(network.getOutgoingMessageWaitTime() == 2 * kj::SECONDS);
  oldSize = network.getCurrentQueueSize();

  auto response1 = promise1.wait(ioContext.waitScope);

  EXPECT_EQ("foo", response1.getX());

  auto response2 = promise2.wait(ioContext.waitScope);

  promise3.wait(ioContext.waitScope);

  EXPECT_EQ(2, callCount);
  EXPECT_TRUE(barFailed);

  // There's still a `Finish` message queued.
  KJ_EXPECT(network.getCurrentQueueCount() > 0);
  KJ_EXPECT(network.getCurrentQueueSize() > 0);
  // Oldest message was sent, next oldest should be 0 seconds old since we haven't incremented
  // the clock yet.
  KJ_EXPECT(network.getOutgoingMessageWaitTime() == 0 * kj::SECONDS);

  // Let any I/O finish.
  kj::Promise<void>(kj::NEVER_DONE).poll(ioContext.waitScope);

  // Now nothing is queued.
  KJ_EXPECT(network.getCurrentQueueCount() == 0);
  KJ_EXPECT(network.getCurrentQueueSize() == 0);

  // Ensure that sending a message after not sending one for some time
  // doesn't return incorrect waitTime statistics.
  clock.increment(10 * kj::SECONDS);

  auto request4 = client.fooRequest();
  request4.setI(123);
  request4.setJ(true);
  auto promise4 = request4.send();

  KJ_EXPECT(network.getCurrentQueueCount() == 1);
  KJ_EXPECT(network.getOutgoingMessageWaitTime() == 0 * kj::SECONDS);
}

TEST(TwoPartyNetwork, Pipelining) {
  auto ioContext = kj::setupAsyncIo();
  int callCount = 0;
  int handleCount = 0;
  int reverseCallCount = 0;  // Calls back from server to client.

  auto serverThread = runServer(*ioContext.provider, callCount, handleCount);
  TwoPartyVatNetwork network(*serverThread.pipe, rpc::twoparty::Side::CLIENT);
  auto rpcClient = makeRpcClient(network);

  bool disconnected = false;
  kj::Promise<void> disconnectPromise = network.onDisconnect().then([&]() { disconnected = true; });

  {
    // Request the particular capability from the server.
    auto client = getBootstrap(rpcClient, rpc::twoparty::Side::SERVER)
        .getTestPipelineRequest().send().getCap();

    {
      // Use the capability.
      auto request = client.getCapRequest();
      request.setN(234);
      request.setInCap(kj::heap<TestInterfaceImpl>(reverseCallCount));

      auto promise = request.send();

      auto pipelineRequest = promise.getOutBox().getCap().fooRequest();
      pipelineRequest.setI(321);
      auto pipelinePromise = pipelineRequest.send();

      auto pipelineRequest2 = promise.getOutBox().getCap()
          .castAs<test::TestExtends>().graultRequest();
      auto pipelinePromise2 = pipelineRequest2.send();

      promise = nullptr;  // Just to be annoying, drop the original promise.

      EXPECT_EQ(0, callCount);
      EXPECT_EQ(0, reverseCallCount);

      auto response = pipelinePromise.wait(ioContext.waitScope);
      EXPECT_EQ("bar", response.getX());

      auto response2 = pipelinePromise2.wait(ioContext.waitScope);
      checkTestMessage(response2);

      EXPECT_EQ(3, callCount);
      EXPECT_EQ(1, reverseCallCount);
    }

    EXPECT_FALSE(disconnected);

    // What if we disconnect?
    // TODO(cleanup): This is kind of cheating, we are shutting down the underlying socket to
    //   simulate a disconnect, but it's weird to pull the rug out from under our VatNetwork like
    //   this and it causes a bit of a race between write failures and read failures. This part of
    //   the test should maybe be restructured.
    serverThread.pipe->shutdownWrite();

    // The other side should also disconnect.
    disconnectPromise.wait(ioContext.waitScope);

    {
      // Use the now-broken capability.
      auto request = client.getCapRequest();
      request.setN(234);
      request.setInCap(kj::heap<TestInterfaceImpl>(reverseCallCount));

      auto promise = request.send();

      auto pipelineRequest = promise.getOutBox().getCap().fooRequest();
      pipelineRequest.setI(321);
      auto pipelinePromise = pipelineRequest.send();

      auto pipelineRequest2 = promise.getOutBox().getCap()
          .castAs<test::TestExtends>().graultRequest();
      auto pipelinePromise2 = pipelineRequest2.send();

      pipelinePromise.then([](auto) {
        KJ_FAIL_EXPECT("should have thrown");
      }, [](kj::Exception&& e) {
        KJ_EXPECT(e.getType() == kj::Exception::Type::DISCONNECTED);
        // I wish we could test stack traces somehow... oh well.
      }).wait(ioContext.waitScope);

      pipelinePromise2.then([](auto) {
        KJ_FAIL_EXPECT("should have thrown");
      }, [](kj::Exception&& e) {
        KJ_EXPECT(e.getType() == kj::Exception::Type::DISCONNECTED);
        // I wish we could test stack traces somehow... oh well.
      }).wait(ioContext.waitScope);

      EXPECT_EQ(3, callCount);
      EXPECT_EQ(1, reverseCallCount);
    }
  }
}

TEST(TwoPartyNetwork, Release) {
  auto ioContext = kj::setupAsyncIo();
  std::atomic<int> handleCount = 0;

  auto serverThread = runHandleReleaseServer(*ioContext.provider, handleCount);
  TwoPartyVatNetwork network(*serverThread.pipe, rpc::twoparty::Side::CLIENT);
  auto rpcClient = makeRpcClient(network);

  // Request the particular capability from the server.
  auto client = getBootstrap(rpcClient, rpc::twoparty::Side::SERVER)
      .getTestMoreStuffRequest().send().getCap();

  auto handle1 = client.getHandleRequest().send().wait(ioContext.waitScope).getHandle();
  auto promise = client.getHandleRequest().send();
  auto handle2 = promise.wait(ioContext.waitScope).getHandle();

  EXPECT_EQ(2, handleCount);

  handle1 = nullptr;

  // There once was a bug where the last outgoing message (and any capabilities attached) would
  // not get cleaned up (until a new message was sent). This appeared to be a bug in Release,
  // because if a client received a message and then released a capability from it but then did
  // not make any further calls, then the capability would not be released because the message
  // introducing it remained the last server -> client message (because a "Release" message has
  // no reply). Here we are explicitly trying to catch this bug. This proves tricky, because when
  // we drop a reference on the client side, there's no particular way to wait for the release
  // message to reach the server except to make a subsequent call and wait for the return -- but
  // that would mask the bug. So, we wait spin waiting for handleCount to change.

  uint maxSpins = 1000;

  while (handleCount > 1) {
    ioContext.provider->getTimer().afterDelay(10 * kj::MILLISECONDS).wait(ioContext.waitScope);
    KJ_ASSERT(--maxSpins > 0);
  }
  EXPECT_EQ(1, handleCount);

  handle2 = nullptr;

  ioContext.provider->getTimer().afterDelay(10 * kj::MILLISECONDS).wait(ioContext.waitScope);
  EXPECT_EQ(1, handleCount);

  promise = nullptr;

  while (handleCount > 0) {
    ioContext.provider->getTimer().afterDelay(10 * kj::MILLISECONDS).wait(ioContext.waitScope);
    KJ_ASSERT(--maxSpins > 0);
  }
  EXPECT_EQ(0, handleCount);
}

TEST(TwoPartyNetwork, Abort) {
  // Verify that aborts are received.

  auto ioContext = kj::setupAsyncIo();
  int callCount = 0;
  int handleCount = 0;

  auto serverThread = runServer(*ioContext.provider, callCount, handleCount);
  TwoPartyVatNetwork network(*serverThread.pipe, rpc::twoparty::Side::CLIENT);

  MallocMessageBuilder refMessage(128);
  auto hostId = refMessage.initRoot<rpc::twoparty::VatId>();
  hostId.setSide(rpc::twoparty::Side::SERVER);

  auto conn = KJ_ASSERT_NONNULL(network.connect(hostId));
  conn->setIdle(false);

  {
    // Send an invalid message (Return to non-existent question).
    auto msg = conn->newOutgoingMessage(128);
    auto body = msg->getBody().initAs<rpc::Message>().initReturn();
    body.setAnswerId(1234);
    body.setCanceled();
    msg->send();
  }

  {
    auto reply = KJ_ASSERT_NONNULL(conn->receiveIncomingMessage().wait(ioContext.waitScope));
    EXPECT_EQ(rpc::Message::ABORT, reply->getBody().getAs<rpc::Message>().which());
  }

  EXPECT_TRUE(conn->receiveIncomingMessage().wait(ioContext.waitScope) == kj::none);
}

TEST(TwoPartyNetwork, ConvenienceClasses) {
  auto ioContext = kj::setupAsyncIo();

  int callCount = 0;
  TwoPartyServer server(kj::heap<TestInterfaceImpl>(callCount));

  auto address = ioContext.provider->getNetwork()
      .parseAddress("127.0.0.1").wait(ioContext.waitScope);

  auto listener = address->listen();
  auto listenPromise = server.listen(*listener);

  address = ioContext.provider->getNetwork()
      .parseAddress("127.0.0.1", listener->getPort()).wait(ioContext.waitScope);

  auto connection = address->connect().wait(ioContext.waitScope);
  TwoPartyClient client(*connection);
  auto cap = client.bootstrap().castAs<test::TestInterface>();

  auto request = cap.fooRequest();
  request.setI(123);
  request.setJ(true);
  EXPECT_EQ(0, callCount);
  auto response = request.send().wait(ioContext.waitScope);
  EXPECT_EQ("foo", response.getX());
  EXPECT_EQ(1, callCount);
}

TEST(TwoPartyNetwork, HugeMessage) {
  auto ioContext = kj::setupAsyncIo();
  int callCount = 0;
  int handleCount = 0;

  auto serverThread = runServer(*ioContext.provider, callCount, handleCount);
  TwoPartyVatNetwork network(*serverThread.pipe, rpc::twoparty::Side::CLIENT);
  auto rpcClient = makeRpcClient(network);

  auto client = getBootstrap(rpcClient, rpc::twoparty::Side::SERVER)
      .getTestMoreStuffRequest().send().getCap();

  // Oversized request fails.
  {
    auto req = client.methodWithDefaultsRequest();
    req.initA(100000000);  // 100 MB

    KJ_EXPECT_THROW_MESSAGE("larger than our single-message size limit",
        req.sendIgnoringResult().wait(ioContext.waitScope));
  }

  // Oversized response fails.
  KJ_EXPECT_THROW_MESSAGE("larger than our single-message size limit",
      client.getEnormousStringRequest().sendIgnoringResult().wait(ioContext.waitScope));

  // Connection is still up.
  {
    auto req = client.getCallSequenceRequest();
    req.setExpected(0);
    KJ_EXPECT(req.send().wait(ioContext.waitScope).getN() == 0);
  }
}

class TestAuthenticatedBootstrapImpl final
    : public test::TestAuthenticatedBootstrap<rpc::twoparty::VatId>::Server {
public:
  TestAuthenticatedBootstrapImpl(rpc::twoparty::VatId::Reader clientId) {
    this->clientId.setRoot(clientId);
  }

protected:
  kj::Promise<void> getCallerId(GetCallerIdContext context) override {
    context.getResults().setCaller(clientId.getRoot<rpc::twoparty::VatId>());
    return kj::READY_NOW;
  }

private:
  MallocMessageBuilder clientId;
};

class TestBootstrapFactory: public BootstrapFactory<rpc::twoparty::VatId> {
public:
  Capability::Client createFor(rpc::twoparty::VatId::Reader clientId) override {
    called = true;
    EXPECT_EQ(rpc::twoparty::Side::CLIENT, clientId.getSide());
    return kj::heap<TestAuthenticatedBootstrapImpl>(clientId);
  }

  bool called = false;
};

kj::AsyncIoProvider::PipeThread runAuthenticatingServer(
    kj::AsyncIoProvider& ioProvider, BootstrapFactory<rpc::twoparty::VatId>& bootstrapFactory) {
  return ioProvider.newPipeThread([&bootstrapFactory](
      kj::AsyncIoProvider& ioProvider, kj::AsyncIoStream& stream, kj::WaitScope& waitScope) {
    TwoPartyVatNetwork network(stream, rpc::twoparty::Side::SERVER);
    auto server = makeRpcServer(network, bootstrapFactory);
    network.onDisconnect().wait(waitScope);
  });
}

TEST(TwoPartyNetwork, BootstrapFactory) {
  auto ioContext = kj::setupAsyncIo();
  TestBootstrapFactory bootstrapFactory;
  auto serverThread = runAuthenticatingServer(*ioContext.provider, bootstrapFactory);
  TwoPartyClient client(*serverThread.pipe);
  auto resp = client.bootstrap().castAs<test::TestAuthenticatedBootstrap<rpc::twoparty::VatId>>()
      .getCallerIdRequest().send().wait(ioContext.waitScope);
  EXPECT_EQ(rpc::twoparty::Side::CLIENT, resp.getCaller().getSide());
  EXPECT_TRUE(bootstrapFactory.called);
}

// =======================================================================================

#if !_WIN32 && !__CYGWIN__  // Windows and Cygwin don't support SCM_RIGHTS.
KJ_TEST("send FD over RPC") {
  auto io = kj::setupAsyncIo();

  int callCount = 0;
  int handleCount = 0;
  TwoPartyServer server(kj::heap<TestMoreStuffImpl>(callCount, handleCount));
  auto pipe = io.provider->newCapabilityPipe();
  server.accept(kj::mv(pipe.ends[0]), 2);
  TwoPartyClient client(*pipe.ends[1], 2);

  auto cap = client.bootstrap().castAs<test::TestMoreStuff>();

  // Check with a number of message sizes. Large messages that bust receive buffer limits
  // must not discard any of the file descriptors we have received with message fragments
  for (size_t fillSize : {1024 * 1024, 65536, 8192, 0}) {
    int pipeFds[2]{};
    KJ_SYSCALL(kj::miniposix::pipe(pipeFds));
    kj::OwnFd in1(pipeFds[0]);
    kj::OwnFd out1(pipeFds[1]);
    KJ_SYSCALL(kj::miniposix::pipe(pipeFds));
    kj::OwnFd in2(pipeFds[0]);
    kj::OwnFd out2(pipeFds[1]);

    capnp::RemotePromise<test::TestMoreStuff::WriteToFdResults> promise = nullptr;
    {
      auto req = cap.writeToFdRequest();

      req.initFill(fillSize);

      // Order reversal intentional, just trying to mix things up.
      req.setFdCap1(kj::heap<TestFdCap>(kj::mv(out2)));
      req.setFdCap2(kj::heap<TestFdCap>(kj::mv(out1)));

      promise = req.send();
    }

    int in3 = KJ_ASSERT_NONNULL(promise.getFdCap3().getFd().wait(io.waitScope));
    KJ_EXPECT(io.lowLevelProvider->wrapInputFd(kj::mv(in3))->readAllText().wait(io.waitScope)
              == "baz");

    {
      auto promise2 = kj::mv(promise);  // make sure the PipelineHook also goes out of scope
      auto response = promise2.wait(io.waitScope);
      KJ_EXPECT(response.getSecondFdPresent());
    }

    KJ_EXPECT(io.lowLevelProvider->wrapInputFd(kj::mv(in1))->readAllText().wait(io.waitScope)
              == "bar");
    KJ_EXPECT(io.lowLevelProvider->wrapInputFd(kj::mv(in2))->readAllText().wait(io.waitScope)
              == "foo");
  }
}

KJ_TEST("FD per message limit") {
  auto io = kj::setupAsyncIo();

  int callCount = 0;
  int handleCount = 0;
  TwoPartyServer server(kj::heap<TestMoreStuffImpl>(callCount, handleCount));
  auto pipe = io.provider->newCapabilityPipe();
  server.accept(kj::mv(pipe.ends[0]), 1);
  TwoPartyClient client(*pipe.ends[1], 1);

  auto cap = client.bootstrap().castAs<test::TestMoreStuff>();

  int pipeFds[2]{};
  KJ_SYSCALL(kj::miniposix::pipe(pipeFds));
  kj::OwnFd in1(pipeFds[0]);
  kj::OwnFd out1(pipeFds[1]);
  KJ_SYSCALL(kj::miniposix::pipe(pipeFds));
  kj::OwnFd in2(pipeFds[0]);
  kj::OwnFd out2(pipeFds[1]);

  capnp::RemotePromise<test::TestMoreStuff::WriteToFdResults> promise = nullptr;
  {
    auto req = cap.writeToFdRequest();

    // Order reversal intentional, just trying to mix things up.
    req.setFdCap1(kj::heap<TestFdCap>(kj::mv(out2)));
    req.setFdCap2(kj::heap<TestFdCap>(kj::mv(out1)));

    promise = req.send();
  }

  int in3 = KJ_ASSERT_NONNULL(promise.getFdCap3().getFd().wait(io.waitScope));
  KJ_EXPECT(io.lowLevelProvider->wrapInputFd(kj::mv(in3))->readAllText().wait(io.waitScope)
            == "baz");

  {
    auto promise2 = kj::mv(promise);  // make sure the PipelineHook also goes out of scope
    auto response = promise2.wait(io.waitScope);
    KJ_EXPECT(!response.getSecondFdPresent());
  }

  KJ_EXPECT(io.lowLevelProvider->wrapInputFd(kj::mv(in1))->readAllText().wait(io.waitScope)
            == "");
  KJ_EXPECT(io.lowLevelProvider->wrapInputFd(kj::mv(in2))->readAllText().wait(io.waitScope)
            == "foo");
}

class FdWriteGate final: public MessageStream {
  // A MessageStream which holds back the first message that has FDs attached until the test
  // releases it, then reports what that FD referred to at the moment it was finally written. This
  // lets a test control what happens in between the RPC system choosing which FD to attach to a
  // message and the message actually being written.

public:
  FdWriteGate(MessageStream& inner, kj::Own<kj::PromiseFulfiller<void>> sawFdWrite,
              kj::Promise<void> release, kj::Own<kj::PromiseFulfiller<void>> wroteFd)
      : inner(inner), sawFdWrite(kj::mv(sawFdWrite)), release(kj::mv(release)),
        wroteFd(kj::mv(wroteFd)) {}

  bool statSucceeded = false;
  mode_t mode = 0;
  // Result of fstat()ing the attached FD at the moment the gated message was written. Valid once
  // the `wroteFd` promise has resolved.

  kj::Promise<kj::Maybe<MessageReaderAndFds>> tryReadMessage(
      kj::ArrayPtr<kj::OwnFd> fdSpace, ReaderOptions options, kj::ArrayPtr<word> scratch) override {
    return inner.tryReadMessage(fdSpace, options, scratch);
  }

  kj::Promise<void> writeMessage(kj::ArrayPtr<const int> fds,
      kj::ArrayPtr<const kj::ArrayPtr<const word>> segments) override {
    if (fds.size() == 0) return inner.writeMessage(fds, segments);

    auto releasePromise = kj::mv(KJ_ASSERT_NONNULL(release, "expected only one message with FDs"));
    release = kj::none;
    sawFdWrite->fulfill();

    // Capturing `fds` and `segments` is safe because MessageStream requires the caller to keep them
    // valid until the promise returned here resolves.
    return releasePromise.then([this, fds, segments]() {
      struct stat stats;
      if (fstat(fds[0], &stats) >= 0) {
        statSucceeded = true;
        mode = stats.st_mode;
      }
      wroteFd->fulfill();
      return inner.writeMessage(fds, segments);
    });
  }

  kj::Promise<void> writeMessages(
      kj::ArrayPtr<kj::ArrayPtr<const kj::ArrayPtr<const word>>> messages) override {
    return inner.writeMessages(messages);
  }

  kj::Maybe<int> getSendBufferSize() override { return inner.getSendBufferSize(); }
  kj::Promise<void> end() override { return inner.end(); }

  // Make sure the overridden virtual methods don't hide the non-virtual overloads.
  using MessageStream::tryReadMessage;
  using MessageStream::writeMessage;
  using MessageStream::writeMessages;

private:
  MessageStream& inner;
  kj::Own<kj::PromiseFulfiller<void>> sawFdWrite;
  kj::Maybe<kj::Promise<void>> release;
  kj::Own<kj::PromiseFulfiller<void>> wroteFd;
};

class FdCapHolder final: public test::TestMoreStuff::Server {
  // Bootstrap which hands out a single capability owning a file descriptor. The descriptor is
  // closed, and `destroyed` fulfilled, when that capability is dropped. getHeld() may only be
  // called once.

public:
  FdCapHolder(kj::OwnFd fd, kj::Own<kj::PromiseFulfiller<void>> destroyed)
      : fd(kj::mv(fd)), destroyed(kj::mv(destroyed)) {}

  kj::Promise<void> getHeld(GetHeldContext context) override {
    context.getResults().setCap(kj::heap<Held>(kj::mv(fd), kj::mv(destroyed)));
    return kj::READY_NOW;
  }

private:
  class Held final: public test::TestInterface::Server {
    // Like `TestFdCap`, but also signals when it is destroyed, which is the moment its
    // descriptor is closed.

  public:
    Held(kj::OwnFd fd, kj::Own<kj::PromiseFulfiller<void>> destroyed)
        : fd(kj::mv(fd)), destroyed(kj::mv(destroyed)) {}
    ~Held() noexcept(false) { destroyed->fulfill(); }

    kj::Maybe<int> getFd() override { return fd.get(); }

  private:
    kj::OwnFd fd;
    kj::Own<kj::PromiseFulfiller<void>> destroyed;
  };

  kj::OwnFd fd;
  kj::Own<kj::PromiseFulfiller<void>> destroyed;
};

KJ_TEST("attached FD outlives a capability dropped before the message is written") {
  // send() is only required to *queue* a message, so the FD chosen for a CapDescriptor may not be
  // written for some time. A capability's FD is only guaranteed to stay open as long as the
  // capability itself, so if the capability is dropped in the meantime, the queued message is left
  // holding a number that has been closed -- or that the OS has since recycled for an unrelated
  // file. The RPC system must keep the capability alive until the message has been written.

  auto io = kj::setupAsyncIo();
  auto pipe = io.provider->newCapabilityPipe();

  // The capability holds one end of a socketpair, so that we can distinguish the FD still being
  // open from its number having been reused by something else.
  int socketFds[2]{};
  KJ_SYSCALL(socketpair(AF_UNIX, SOCK_STREAM, 0, socketFds));
  kj::OwnFd peerEnd(socketFds[0]);
  kj::OwnFd heldEnd(socketFds[1]);

  auto sawFdWrite = kj::newPromiseAndFulfiller<void>();
  auto release = kj::newPromiseAndFulfiller<void>();
  auto wroteFd = kj::newPromiseAndFulfiller<void>();
  auto destroyed = kj::newPromiseAndFulfiller<void>();

  AsyncCapabilityMessageStream serverStream(*pipe.ends[0]);
  FdWriteGate gate(serverStream, kj::mv(sawFdWrite.fulfiller), kj::mv(release.promise),
      kj::mv(wroteFd.fulfiller));
  TwoPartyVatNetwork network(gate, 1, rpc::twoparty::Side::SERVER);
  auto rpcServer = makeRpcServer(network, test::TestMoreStuff::Client(
      kj::heap<FdCapHolder>(kj::mv(heldEnd), kj::mv(destroyed.fulfiller))));

  TwoPartyClient client(*pipe.ends[1], 1);
  auto promise = client.bootstrap().castAs<test::TestMoreStuff>().getHeldRequest().send();

  // Wait until the server has built its Return message and chosen the FD to attach to it.
  sawFdWrite.promise.wait(io.waitScope);

  // Abandon the question. Because the Return hasn't arrived yet, the Finish sets
  // releaseResultCaps, so the server drops the export -- the only other reference to the
  // capability -- while its Return is still sitting in the write queue.
  { auto abandoned = kj::mv(promise); }

  // The capability must survive regardless, since the queued message still refers to its FD.
  KJ_EXPECT(!destroyed.promise.poll(io.waitScope));

  // Let the write proceed, and confirm the peer is being handed the socket we meant to send.
  release.fulfiller->fulfill();
  wroteFd.promise.wait(io.waitScope);
  KJ_EXPECT(gate.statSucceeded);
  KJ_EXPECT((gate.mode & S_IFMT) == S_IFSOCK, gate.mode);
}
#endif  // !_WIN32 && !__CYGWIN__

// =======================================================================================

class MockSndbufStream final: public kj::AsyncIoStream {
public:
  MockSndbufStream(kj::Own<AsyncIoStream> inner, size_t& window, size_t& written)
      : inner(kj::mv(inner)), window(window), written(written) {}

  kj::Promise<size_t> tryRead(void* buffer, size_t minBytes, size_t maxBytes) override {
    return inner->tryRead(buffer, minBytes, maxBytes);
  }
  kj::Maybe<uint64_t> tryGetLength() override {
    return inner->tryGetLength();
  }
  kj::Promise<uint64_t> pumpTo(AsyncOutputStream& output, uint64_t amount) override {
    return inner->pumpTo(output, amount);
  }
  kj::Promise<void> write(kj::ArrayPtr<const byte> buffer) override {
    written += buffer.size();
    return inner->write(buffer);
  }
  kj::Promise<void> write(kj::ArrayPtr<const kj::ArrayPtr<const byte>> pieces) override {
    for (auto& piece: pieces) written += piece.size();
    return inner->write(pieces);
  }
  kj::Maybe<kj::Promise<uint64_t>> tryPumpFrom(
      kj::AsyncInputStream& input, uint64_t amount) override {
    return inner->tryPumpFrom(input, amount);
  }
  kj::Promise<void> whenWriteDisconnected() override { return inner->whenWriteDisconnected(); }
  void shutdownWrite() override { return inner->shutdownWrite(); }
  void abortRead() override { return inner->abortRead(); }

  void getsockopt(int level, int option, void* value, uint* length) override {
    if (level == SOL_SOCKET && option == SO_SNDBUF) {
      KJ_ASSERT(*length == sizeof(int));
      *reinterpret_cast<int*>(value) = window;
    } else {
      KJ_UNIMPLEMENTED("not implemented for test", level, option);
    }
  }

private:
  kj::Own<AsyncIoStream> inner;
  size_t& window;
  size_t& written;
};

KJ_TEST("Streaming over RPC") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  auto pipe = kj::newTwoWayPipe();

  size_t window = 1024;
  size_t clientWritten = 0;
  size_t serverWritten = 0;

  pipe.ends[0] = kj::heap<MockSndbufStream>(kj::mv(pipe.ends[0]), window, clientWritten);
  pipe.ends[1] = kj::heap<MockSndbufStream>(kj::mv(pipe.ends[1]), window, serverWritten);

  auto ownServer = kj::heap<TestStreamingImpl>();
  auto& server = *ownServer;
  test::TestStreaming::Client serverCap(kj::mv(ownServer));

  TwoPartyClient tpClient(*pipe.ends[0]);
  TwoPartyClient tpServer(*pipe.ends[1], serverCap, rpc::twoparty::Side::SERVER);

  auto cap = tpClient.bootstrap().castAs<test::TestStreaming>();

  // Send stream requests until we can't anymore.
  kj::Promise<void> promise = kj::READY_NOW;
  uint count = 0;
  while (promise.poll(waitScope)) {
    promise.wait(waitScope);

    auto req = cap.doStreamIRequest();
    req.setI(++count);
    promise = req.send();
  }

  // We should have sent... several.
  KJ_EXPECT(count > 5);

  // Now, cause calls to finish server-side one-at-a-time and check that this causes the client
  // side to be willing to send more.
  uint countReceived = 0;
  for (uint i = 0; i < 50; i++) {
    KJ_EXPECT(server.iSum == ++countReceived);
    server.iSum = 0;
    KJ_ASSERT_NONNULL(server.fulfiller)->fulfill();

    KJ_ASSERT(promise.poll(waitScope));
    promise.wait(waitScope);

    auto req = cap.doStreamIRequest();
    req.setI(++count);
    promise = req.send();
    if (promise.poll(waitScope)) {
      // We'll see a couple of instances where completing one request frees up space to make two
      // more. This is because the first few requests we made are a little bit larger than the
      // rest due to being pipelined on the bootstrap. Once the bootstrap resolves, the request
      // size gets smaller.
      promise.wait(waitScope);
      req = cap.doStreamIRequest();
      req.setI(++count);
      promise = req.send();

      // We definitely shouldn't have freed up stream space for more than two additional requests!
      KJ_ASSERT(!promise.poll(waitScope));
    }
  }
}

KJ_TEST("Streaming over a chain of local and remote RPC calls") {
  // This test verifies that a local RPC call that eventually resolves to a remote RPC call will
  // still support streaming calls over the remote connection.

  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  // Set up a local server that will eventually delegate requests to a remote server.
  auto localPaf = kj::newPromiseAndFulfiller<test::TestStreaming::Client>();
  test::TestStreaming::Client promisedClient(kj::mv(localPaf.promise));

  uint count = 0;
  auto req = promisedClient.doStreamIRequest();
  req.setI(++count);
  auto promise = req.send();

  // Expect streaming request to be blocked on promised client.
  KJ_EXPECT(!promise.poll(waitScope));

  // Set up a remote server with a flow control window for streaming.
  auto pipe = kj::newTwoWayPipe();

  size_t window = 1024;
  size_t clientWritten = 0;
  size_t serverWritten = 0;

  pipe.ends[0] = kj::heap<MockSndbufStream>(kj::mv(pipe.ends[0]), window, clientWritten);
  pipe.ends[1] = kj::heap<MockSndbufStream>(kj::mv(pipe.ends[1]), window, serverWritten);

  auto remotePaf = kj::newPromiseAndFulfiller<test::TestStreaming::Client>();
  test::TestStreaming::Client serverCap(kj::mv(remotePaf.promise));

  TwoPartyClient tpClient(*pipe.ends[0]);
  TwoPartyClient tpServer(*pipe.ends[1], kj::mv(serverCap), rpc::twoparty::Side::SERVER);

  auto clientCap = tpClient.bootstrap().castAs<test::TestStreaming>();

  // Expect streaming request to be unblocked by fulfilling promised client with remote server.
  localPaf.fulfiller->fulfill(kj::mv(clientCap));
  KJ_EXPECT(promise.poll(waitScope));

  // Send stream requests until we can't anymore.
  while (promise.poll(waitScope)) {
    promise.wait(waitScope);

    auto req = promisedClient.doStreamIRequest();
    req.setI(++count);
    promise = req.send();
    KJ_ASSERT(count < 1000);
  }

  // Expect several stream requests to have fit in the flow control window.
  KJ_EXPECT(count > 5);

  auto finishReq = promisedClient.finishStreamRequest();
  auto finishPromise = finishReq.send();
  KJ_EXPECT(!finishPromise.poll(waitScope));

  // Finish calls on server
  auto ownServer = kj::heap<TestStreamingImpl>();
  auto& server = *ownServer;
  remotePaf.fulfiller->fulfill(kj::mv(ownServer));
  KJ_EXPECT(!promise.poll(waitScope));

  uint countReceived = 0;
  for (uint i = 0; i < count; i++) {
    KJ_EXPECT(server.iSum == ++countReceived);
    server.iSum = 0;
    KJ_ASSERT_NONNULL(server.fulfiller)->fulfill();

    if (i < count - 1) {
      KJ_EXPECT(!finishPromise.poll(waitScope));
    }
  }

  KJ_EXPECT(finishPromise.poll(waitScope));
  finishPromise.wait(waitScope);
}

KJ_TEST("Streaming over RPC then unwrap with CapabilitySet") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  auto pipe = kj::newTwoWayPipe();

  CapabilityServerSet<test::TestStreaming> capSet;

  auto ownServer = kj::heap<TestStreamingImpl>();
  auto& server = *ownServer;
  auto serverCap = capSet.add(kj::mv(ownServer));

  auto paf = kj::newPromiseAndFulfiller<test::TestStreaming::Client>();

  TwoPartyClient tpClient(*pipe.ends[0], serverCap);
  TwoPartyClient tpServer(*pipe.ends[1], kj::mv(paf.promise), rpc::twoparty::Side::SERVER);

  auto clientCap = tpClient.bootstrap().castAs<test::TestStreaming>();

  // Send stream requests until we can't anymore.
  kj::Promise<void> promise = kj::READY_NOW;
  uint count = 0;
  while (promise.poll(waitScope)) {
    promise.wait(waitScope);

    auto req = clientCap.doStreamIRequest();
    req.setI(++count);
    promise = req.send();
  }

  // We should have sent... several.
  KJ_EXPECT(count > 10);

  // Now try to unwrap.
  auto unwrapPromise = capSet.getLocalServer(clientCap);

  // It won't work yet, obviously, because we haven't resolved the promise.
  KJ_EXPECT(!unwrapPromise.poll(waitScope));

  // So do that.
  paf.fulfiller->fulfill(tpServer.bootstrap().castAs<test::TestStreaming>());
  clientCap.whenResolved().wait(waitScope);

  // But the unwrap still doesn't resolve because streaming requests are queued up.
  KJ_EXPECT(!unwrapPromise.poll(waitScope));

  // OK, let's resolve a streaming request.
  KJ_ASSERT_NONNULL(server.fulfiller)->fulfill();

  // All of our call promises have now completed from the client's perspective.
  promise.wait(waitScope);

  // But we still can't unwrap, because calls are queued server-side.
  KJ_EXPECT(!unwrapPromise.poll(waitScope));

  // Let's even make one more call now. But this is actually a local call since the promise
  // resolved.
  {
    auto req = clientCap.doStreamIRequest();
    req.setI(++count);
    promise = req.send();
  }

  // Because it's a local call, it doesn't resolve early. The window is no longer in effect.
  KJ_EXPECT(!promise.poll(waitScope));
  KJ_ASSERT_NONNULL(server.fulfiller)->fulfill();
  KJ_EXPECT(!promise.poll(waitScope));
  KJ_ASSERT_NONNULL(server.fulfiller)->fulfill();
  KJ_EXPECT(!promise.poll(waitScope));
  KJ_ASSERT_NONNULL(server.fulfiller)->fulfill();
  KJ_EXPECT(!promise.poll(waitScope));
  KJ_ASSERT_NONNULL(server.fulfiller)->fulfill();
  KJ_EXPECT(!promise.poll(waitScope));

  // Our unwrap promise is also still not resolved.
  KJ_EXPECT(!unwrapPromise.poll(waitScope));

  // Close out stream calls until it does resolve!
  while (!unwrapPromise.poll(waitScope)) {
    KJ_ASSERT_NONNULL(server.fulfiller)->fulfill();
  }

  // Now we can unwrap!
  KJ_EXPECT(&KJ_ASSERT_NONNULL(unwrapPromise.wait(waitScope)) == &server);

  // But our last stream call still isn't done.
  KJ_EXPECT(!promise.poll(waitScope));

  // Finish it.
  KJ_ASSERT_NONNULL(server.fulfiller)->fulfill();
  promise.wait(waitScope);
}

KJ_TEST("promise cap resolves between starting request and sending it") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);
  auto pipe = kj::newTwoWayPipe();

  // Client exports TestCallOrderImpl as its bootstrap.
  TwoPartyClient client(*pipe.ends[0], kj::heap<TestCallOrderImpl>(), rpc::twoparty::Side::CLIENT);

  // Server exports a promise, which will later resolve to loop back to the capability the client
  // exported.
  auto paf = kj::newPromiseAndFulfiller<Capability::Client>();
  TwoPartyClient server(*pipe.ends[1], kj::mv(paf.promise), rpc::twoparty::Side::SERVER);

  // Create a request but don't send it yet.
  auto cap = client.bootstrap().castAs<test::TestCallOrder>();
  auto req1 = cap.getCallSequenceRequest();

  // Fulfill the promise now so that the server's bootstrap loops back to the client's bootstrap.
  paf.fulfiller->fulfill(server.bootstrap());
  cap.whenResolved().wait(waitScope);

  // Send the request we created earlier, and also create and send a second request.
  auto promise1 = req1.send();
  auto promise2 = cap.getCallSequenceRequest().send();

  // They should arrive in order of send()s.
  auto n1 = promise1.wait(waitScope).getN();
  KJ_EXPECT(n1 == 0, n1);
  auto n2 = promise2.wait(waitScope).getN();
  KJ_EXPECT(n2 == 1, n2);
}

void stayBusy(kj::WaitScope& waitScope) {
  // Lets the event loop run for many turns without ever going idle.
  for (auto i KJ_UNUSED: kj::zeroTo(64)) {
    kj::yield().wait(waitScope);
  }
}

struct DueWrite {
  // Watches one WriteBatchTrigger::whenDue() promise.

  bool due = false;
  kj::Promise<void> task;

  DueWrite(WriteBatchTrigger& trigger, size_t queued)
      : task(trigger.whenDue(queued).then([this]() { due = true; }).eagerlyEvaluate(nullptr)) {}
};

KJ_TEST("WriteBatchTrigger without a limit is due only when the event loop goes idle") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);
  KJ_ASSERT(WriteBatchTrigger::getLimit().max == 0);

  WriteBatchTrigger trigger;
  DueWrite write(trigger, 1);
  trigger.queueGrew(1000);
  stayBusy(waitScope);
  KJ_EXPECT(!write.due);

  waitScope.poll();
  KJ_EXPECT(write.due);
}

KJ_TEST("WriteBatchTrigger with a limit is due when the queue fills, and adapts the limit") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);
  WriteBatchTrigger::setLimit({.first = 2, .max = 8});
  KJ_DEFER(WriteBatchTrigger::setLimit({}));

  WriteBatchTrigger trigger;

  // Starts a write with `queued` messages waiting, lets the queue grow to `grownTo` while the
  // loop stays busy, and checks that only the last message makes the write due.
  auto expectFullAt = [&](size_t queued, size_t grownTo) {
    KJ_CONTEXT(queued, grownTo);
    DueWrite write(trigger, queued);
    while (queued < grownTo) {
      stayBusy(waitScope);
      KJ_EXPECT(!write.due);
      trigger.queueGrew(++queued);
    }
    stayBusy(waitScope);
    KJ_EXPECT(write.due);
  };

  // The limit starts at 2 and doubles each time a queue fills, up to 8.
  expectFullAt(1, 2);
  expectFullAt(1, 4);
  expectFullAt(1, 8);
  expectFullAt(1, 8);

  // A queue that filled while the previous write was in progress is due at once.
  expectFullAt(8, 8);

  // Once the loop's queue has been empty, the limit is 2 again, whether or not a write was
  // waiting.
  waitScope.poll();
  expectFullAt(1, 2);
  {
    DueWrite write(trigger, 3);
    stayBusy(waitScope);
    KJ_EXPECT(!write.due);
    waitScope.poll();
    KJ_EXPECT(write.due);
  }
  expectFullAt(1, 2);

  // Growth reported after a write has taken the queue belongs to no write, so it does not count
  // as a fill: the limit is still 4.
  trigger.queueGrew(100);
  expectFullAt(1, 4);

  // Nor does growth reported after a write was abandoned while it waited.
  waitScope.poll();
  {
    DueWrite write(trigger, 1);
    stayBusy(waitScope);
    KJ_EXPECT(!write.due);
  }
  trigger.queueGrew(100);
  expectFullAt(1, 2);
}

KJ_TEST("WriteBatchTrigger's limit grows to `max` without overflowing") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);
  constexpr uint MAX = kj::maxValue;
  WriteBatchTrigger::setLimit({.first = 3, .max = MAX});
  KJ_DEFER(WriteBatchTrigger::setLimit({}));

  WriteBatchTrigger trigger;
  // Each write is due at once and doubles the limit: 3, 6, 12 and so on.
  size_t limit = 3;
  for (auto i KJ_UNUSED: kj::zeroTo(40)) {
    {
      DueWrite below(trigger, limit - 1);
      stayBusy(waitScope);
      KJ_EXPECT(!below.due, limit);
    }
    DueWrite at(trigger, limit);
    stayBusy(waitScope);
    KJ_ASSERT(at.due, limit);
    limit = limit > MAX / 2 ? MAX : limit * 2;
  }
  KJ_EXPECT(limit == MAX);
}

KJ_TEST("a WriteBatchTrigger can be destroyed before or after a promise that waits on it") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);
  WriteBatchTrigger::setLimit({.first = 2, .max = 8});
  KJ_DEFER(WriteBatchTrigger::setLimit({}));

  {
    auto trigger = kj::heap<WriteBatchTrigger>();
    DueWrite write(*trigger, 1);
    trigger = nullptr;
    // The promise still resolves when the loop's queue is empty.
    waitScope.poll();
    KJ_EXPECT(write.due);
  }
  {
    WriteBatchTrigger trigger;
    { DueWrite write(trigger, 1); }
    trigger.queueGrew(100);
  }
}

KJ_TEST("a WriteBatchTrigger can be destroyed before a promise that no longer waits on it") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);
  WriteBatchTrigger::setLimit({.first = 2, .max = 8});
  KJ_DEFER(WriteBatchTrigger::setLimit({}));

  {
    // The queue filled.
    auto trigger = kj::heap<WriteBatchTrigger>();
    DueWrite write(*trigger, 1);
    trigger->queueGrew(2);
    trigger = nullptr;
    waitScope.poll();
    KJ_EXPECT(write.due);
  }
  {
    // The queue is held.
    auto trigger = kj::heap<WriteBatchTrigger>();
    DueWrite write(*trigger, 1);
    trigger->hold();
    trigger = nullptr;
    waitScope.poll();
    KJ_EXPECT(write.due);
  }
  {
    // A later promise took over.
    auto trigger = kj::heap<WriteBatchTrigger>();
    DueWrite first(*trigger, 1);
    DueWrite second(*trigger, 1);
    trigger = nullptr;
    waitScope.poll();
    KJ_EXPECT(first.due);
    KJ_EXPECT(second.due);
  }
}

KJ_TEST("a second WriteBatchTrigger::whenDue() takes over watching the queue") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);
  WriteBatchTrigger::setLimit({.first = 2, .max = 8});
  KJ_DEFER(WriteBatchTrigger::setLimit({}));

  WriteBatchTrigger trigger;
  DueWrite first(trigger, 1);
  auto second = kj::heap<DueWrite>(trigger, 1);
  trigger.queueGrew(2);
  stayBusy(waitScope);
  KJ_EXPECT(!first.due);
  KJ_EXPECT(second->due);

  // Dropping the second, which is no longer the waiter, leaves a later one in place.
  DueWrite third(trigger, 1);
  second = nullptr;
  trigger.queueGrew(4);
  stayBusy(waitScope);
  KJ_EXPECT(third.due);

  waitScope.poll();
  KJ_EXPECT(first.due);
}

KJ_TEST("a write that is due immediately also replaces the previous waiter") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);
  WriteBatchTrigger::setLimit({.first = 2, .max = 8});
  KJ_DEFER(WriteBatchTrigger::setLimit({}));

  WriteBatchTrigger trigger;
  DueWrite first(trigger, 1);
  DueWrite second(trigger, 2);
  trigger.queueGrew(4);
  stayBusy(waitScope);
  KJ_EXPECT(second.due);
  KJ_EXPECT(!first.due);

  waitScope.poll();
  KJ_EXPECT(first.due);
}

KJ_TEST("WriteBatchTrigger::hold() keeps a queue from filling until the event loop goes idle") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);
  WriteBatchTrigger::setLimit({.first = 2, .max = 8});
  KJ_DEFER(WriteBatchTrigger::setLimit({}));

  WriteBatchTrigger trigger;
  {
    // A pending write stops watching the queue, and a new one doesn't start.
    DueWrite pending(trigger, 1);
    trigger.hold();
    KJ_EXPECT(trigger.isHeld());
    trigger.queueGrew(100);
    DueWrite later(trigger, 100);
    stayBusy(waitScope);
    KJ_EXPECT(!pending.due);
    KJ_EXPECT(!later.due);

    waitScope.poll();
    KJ_EXPECT(pending.due);
    KJ_EXPECT(later.due);
  }

  // Once the loop's queue has been empty, the queue fills at 2 again.
  KJ_EXPECT(!trigger.isHeld());
  {
    DueWrite write(trigger, 1);
    trigger.queueGrew(2);
    stayBusy(waitScope);
    KJ_EXPECT(write.due);
  }

  // A write that was already due stays due, which is why it has to check isHeld().
  {
    DueWrite write(trigger, 1);
    trigger.queueGrew(4);
    trigger.hold();
    stayBusy(waitScope);
    KJ_EXPECT(write.due);
    KJ_EXPECT(trigger.isHeld());
  }
  waitScope.poll();
  KJ_EXPECT(!trigger.isHeld());
}

KJ_TEST("WriteBatchTrigger::hold() does nothing without a limit") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);
  KJ_ASSERT(WriteBatchTrigger::getLimit().max == 0);

  WriteBatchTrigger trigger;
  trigger.hold();
  KJ_EXPECT(!trigger.isHeld());
}

class GatedTestInterfaceImpl final: public test::TestInterface::Server {
  // foo() succeeds once `gates[i]` resolves, where `i` is its parameter. bar() fails once
  // `gates[1]` resolves.

public:
  using Gates = kj::Maybe<kj::ForkedPromise<void>>[2];

  explicit GatedTestInterfaceImpl(Gates& gates): gates(gates) {}

  kj::Promise<void> foo(FooContext context) override {
    return gate(context.getParams().getI()).then([context]() mutable {
      context.getResults().setX("foo");
    });
  }

  kj::Promise<void> bar(BarContext context) override {
    return gate(1).then([]() { KJ_FAIL_REQUIRE("test exception"); });
  }

private:
  Gates& gates;

  kj::Promise<void> gate(uint index) {
    return KJ_ASSERT_NONNULL(gates[index]).addBranch();
  }
};

KJ_TEST("TwoPartyVatNetwork writes the return of a failed call only when the event loop goes "
        "idle") {
  WriteBatchTrigger::setLimit({.first = 2, .max = 4});
  KJ_DEFER(WriteBatchTrigger::setLimit({}));

  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);
  auto pipe = kj::newTwoWayPipe();
  GatedTestInterfaceImpl::Gates gates;
  TwoPartyClient client(*pipe.ends[0]);
  TwoPartyClient server(
      *pipe.ends[1], kj::heap<GatedTestInterfaceImpl>(gates), rpc::twoparty::Side::SERVER);
  auto cap = client.bootstrap().castAs<test::TestInterface>();

  struct Call {
    bool returned = false;
    kj::Promise<void> task;

    explicit Call(kj::Promise<void> promise)
        : task(promise.then([this]() { returned = true; }, [this](kj::Exception&&) {
            returned = true;
          }).eagerlyEvaluate(nullptr)) {}
  };

  // Has the server answer `earlier` successful calls, keeps the loop busy, then has it answer
  // the calls in `burst` in one burst, where 's' is a call that succeeds and 'f' one that fails,
  // and keeps the loop busy again. Returns how many calls had returned by then.
  auto returnedWhileBusy = [&](uint earlier, kj::StringPtr burst) {
    KJ_CONTEXT(earlier, burst);
    auto firstGate = kj::newPromiseAndFulfiller<void>();
    auto secondGate = kj::newPromiseAndFulfiller<void>();
    gates[0] = firstGate.promise.fork();
    gates[1] = secondGate.promise.fork();

    kj::Vector<kj::Own<Call>> calls;
    auto succeed = [&](uint gate) {
      auto request = cap.fooRequest();
      request.setI(gate);
      calls.add(kj::heap<Call>(request.send().ignoreResult()));
    };
    for (auto i KJ_UNUSED: kj::zeroTo(earlier)) succeed(0);
    for (char c: burst) {
      if (c == 's') {
        succeed(1);
      } else {
        calls.add(kj::heap<Call>(cap.barRequest().send().ignoreResult()));
      }
    }
    // The loop goes idle with every call delivered and no return queued.
    waitScope.poll();

    firstGate.fulfiller->fulfill();
    stayBusy(waitScope);
    secondGate.fulfiller->fulfill();
    stayBusy(waitScope);
    uint returned = 0;
    for (auto& call: calls) returned += call->returned;

    waitScope.poll();
    for (auto& call: calls) KJ_EXPECT(call->returned);
    return returned;
  };

  // Two returns fill the queue, and are written while the loop is busy.
  KJ_EXPECT(returnedWhileBusy(0, "ss") == 2);

  // Not if the queue also holds the return of a failed call, wherever that is in the queue.
  KJ_EXPECT(returnedWhileBusy(0, "ff") == 0);
  KJ_EXPECT(returnedWhileBusy(0, "ssf") == 0);

  // The return of a failed call stops only the write that would have taken it.
  KJ_EXPECT(returnedWhileBusy(2, "f") == 2);
}

KJ_TEST("TwoPartyVatNetwork holds a queue that a deferred message joins after it filled") {
  WriteBatchTrigger::setLimit({.first = 2, .max = 4});
  KJ_DEFER(WriteBatchTrigger::setLimit({}));

  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);
  auto pipe = kj::newTwoWayPipe();
  TwoPartyVatNetwork network(*pipe.ends[0], rpc::twoparty::Side::CLIENT);
  MallocMessageBuilder vatId;
  vatId.initRoot<rpc::twoparty::VatId>().setSide(rpc::twoparty::Side::SERVER);
  auto connection = KJ_ASSERT_NONNULL(network.connect(vatId.getRoot<rpc::twoparty::VatId>()));
  connection->setIdle(false);

  bool written = false;
  kj::byte buffer[1024]{};
  auto read = pipe.ends[1]->tryRead(buffer, 1, sizeof(buffer)).then([&](size_t) {
    written = true;
  }).eagerlyEvaluate(nullptr);
  auto newMessage = [&]() {
    auto message = connection->newOutgoingMessage(8);
    message->getBody().initAs<rpc::Message>().initAbort().setReason("test");
    return message;
  };

  // The write is scheduled, and waits for the queue to fill.
  newMessage()->send();
  stayBusy(waitScope);
  KJ_EXPECT(!written);

  // The second message fills the queue. The deferred one joins it before the write runs.
  newMessage()->send();
  newMessage()->sendDeferred();
  stayBusy(waitScope);
  KJ_EXPECT(!written);

  waitScope.poll();
  KJ_EXPECT(written);
}

KJ_TEST("TwoPartyVatNetwork writes a full queue before the event loop goes idle") {
  KJ_DEFER(WriteBatchTrigger::setLimit({}));

  for (bool limited: {false, true}) {
    KJ_CONTEXT(limited);
    WriteBatchTrigger::setLimit(
        limited ? WriteBatchTrigger::Limit{.first = 2, .max = 4} : WriteBatchTrigger::Limit{});

    kj::EventLoop loop;
    kj::WaitScope waitScope(loop);
    auto pipe = kj::newTwoWayPipe();

    int callCount = 0;
    TwoPartyClient client(*pipe.ends[0]);
    TwoPartyClient server(*pipe.ends[1], kj::heap<TestInterfaceImpl>(callCount),
        rpc::twoparty::Side::SERVER);

    // Get the bootstrap exchange out of the way, and everything it queued written.
    auto cap = client.bootstrap().castAs<test::TestInterface>();
    cap.whenResolved().wait(waitScope);
    waitScope.poll();

    kj::Vector<kj::Promise<void>> calls;
    auto call = [&](uint count) {
      for (auto i KJ_UNUSED: kj::zeroTo(count)) {
        auto request = cap.fooRequest();
        request.setI(123);
        request.setJ(true);
        calls.add(request.send().ignoreResult());
      }
      stayBusy(waitScope);
    };
    // How many calls have reached the server, given how many would have with the limit.
    auto expectDelivered = [&](int withLimit, int without) {
      KJ_EXPECT(callCount == (limited ? withLimit : without), callCount, withLimit, without);
    };

    // One call is not a full queue, so it waits while the loop stays busy. The second fills it.
    call(1);
    expectDelivered(0, 0);
    call(1);
    expectDelivered(2, 0);

    // That write started full, so the limit is now 4, where it stays.
    call(3);
    expectDelivered(2, 0);
    call(1);
    expectDelivered(6, 0);
    call(3);
    expectDelivered(6, 0);

    // When the loop goes idle everything is written, and the limit is 2 again.
    waitScope.poll();
    expectDelivered(9, 9);
    call(1);
    expectDelivered(9, 9);
    call(1);
    expectDelivered(11, 9);

    kj::joinPromises(calls.releaseAsArray()).wait(waitScope);
    KJ_EXPECT(callCount == 11);
  }
}

KJ_TEST("write error propagates to read error") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);
  auto frontPipe = kj::newTwoWayPipe();
  auto backPipe = kj::newTwoWayPipe();

  TwoPartyClient client(*frontPipe.ends[0]);

  int callCount;
  TwoPartyClient server(*backPipe.ends[1], kj::heap<TestInterfaceImpl>(callCount),
                        rpc::twoparty::Side::SERVER);

  auto pumpUpTask = frontPipe.ends[1]->pumpTo(*backPipe.ends[0]);
  auto pumpDownTask = backPipe.ends[0]->pumpTo(*frontPipe.ends[1]);

  auto cap = client.bootstrap().castAs<test::TestInterface>();

  // Make sure the connections work.
  {
    auto req = cap.fooRequest();
    req.setI(123);
    req.setJ(true);
    auto resp = req.send().wait(waitScope);
    EXPECT_EQ("foo", resp.getX());
  }

  // Disconnect upstream task in such a way that future writes on the client will fail, but the
  // server doesn't notice the disconnect and so won't react.
  pumpUpTask = nullptr;
  frontPipe.ends[1]->abortRead();  // causes write() on ends[0] to fail in the future

  {
    auto req = cap.fooRequest();
    req.setI(123);
    req.setJ(true);
    auto promise = req.send().then([](auto) {
      KJ_FAIL_EXPECT("expected exception");
    }, [](kj::Exception&& e) {
      KJ_ASSERT(e.getDescription() == "abortRead() has been called");
    });

    KJ_ASSERT(promise.poll(waitScope));
    promise.wait(waitScope);
  }
}

class TestStreamingCancellationBug final: public test::TestStreaming::Server {
public:
  uint iSum = 0;
  kj::Maybe<kj::Own<kj::PromiseFulfiller<void>>> fulfiller;

  kj::Promise<void> doStreamI(DoStreamIContext context) override {
    auto paf = kj::newPromiseAndFulfiller<void>();
    fulfiller = kj::mv(paf.fulfiller);
    return paf.promise.then([this,context]() mutable {
      // Don't count the sum until here so we actually detect if the call is canceled.
      iSum += context.getParams().getI();
    });
  }

  kj::Promise<void> finishStream(FinishStreamContext context) override {
    auto results = context.getResults();
    results.setTotalI(iSum);
    return kj::READY_NOW;
  }
};

KJ_TEST("Streaming over RPC no premature cancellation when client dropped") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  auto pipe = kj::newTwoWayPipe();

  auto ownServer = kj::heap<TestStreamingCancellationBug>();
  auto& server = *ownServer;
  test::TestStreaming::Client serverCap = kj::mv(ownServer);

  TwoPartyClient tpClient(*pipe.ends[0]);
  TwoPartyClient tpServer(*pipe.ends[1], kj::mv(serverCap), rpc::twoparty::Side::SERVER);

  auto client = tpClient.bootstrap().castAs<test::TestStreaming>();

  kj::Promise<void> promise1 = nullptr, promise2 = nullptr;

  {
    auto req = client.doStreamIRequest();
    req.setI(123);
    promise1 = req.send();
  }
  {
    auto req = client.doStreamIRequest();
    req.setI(456);
    promise2 = req.send();
  }

  auto finishPromise = client.finishStreamRequest().send();

  KJ_EXPECT(server.iSum == 0);

  // Drop the client. This shouldn't cause a problem for the already-running RPCs.
  { auto drop = kj::mv(client); }

  while (!finishPromise.poll(waitScope)) {
    KJ_ASSERT_NONNULL(server.fulfiller)->fulfill();
  }

  finishPromise.wait(waitScope);
  KJ_EXPECT(server.iSum == 579);
}

KJ_TEST("Dropping capability during call doesn't destroy server") {
  class TestInterfaceImpl final: public test::TestInterface::Server {
    // An object which increments a count in the constructor and decrements it in the destructor,
    // to detect when it is destroyed. The object's foo() method also sets a fulfiller to use to
    // cause the method to complete.
  public:
    TestInterfaceImpl(uint& count, kj::Maybe<kj::Own<kj::PromiseFulfiller<void>>>& fulfillerSlot)
        : count(count), fulfillerSlot(fulfillerSlot) { ++count; }
    ~TestInterfaceImpl() noexcept(false) { --count; }

    kj::Promise<void> foo(FooContext context) override {
      auto paf = kj::newPromiseAndFulfiller<void>();
      fulfillerSlot = kj::mv(paf.fulfiller);
      return kj::mv(paf.promise);
    }

  private:
    uint& count;
    kj::Maybe<kj::Own<kj::PromiseFulfiller<void>>>& fulfillerSlot;
  };

  class TestBootstrapImpl final: public test::TestMoreStuff::Server {
    // Bootstrap object which just vends instances of `TestInterfaceImpl`.
  public:
    TestBootstrapImpl(uint& count, kj::Maybe<kj::Own<kj::PromiseFulfiller<void>>>& fulfillerSlot)
        : count(count), fulfillerSlot(fulfillerSlot) {}

    kj::Promise<void> getHeld(GetHeldContext context) override {
      context.initResults().setCap(kj::heap<TestInterfaceImpl>(count, fulfillerSlot));
      return kj::READY_NOW;
    }

  private:
    uint& count;
    kj::Maybe<kj::Own<kj::PromiseFulfiller<void>>>& fulfillerSlot;
  };

  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);
  auto pipe = kj::newTwoWayPipe();

  uint count = 0;
  kj::Maybe<kj::Own<kj::PromiseFulfiller<void>>> fulfillerSlot;
  test::TestMoreStuff::Client bootstrap = kj::heap<TestBootstrapImpl>(count, fulfillerSlot);

  TwoPartyClient tpClient(*pipe.ends[0]);
  TwoPartyClient tpServer(*pipe.ends[1], kj::mv(bootstrap), rpc::twoparty::Side::SERVER);

  auto cap = tpClient.bootstrap().castAs<test::TestMoreStuff>().getHeldRequest().send().getCap();

  waitScope.poll();
  auto promise = cap.fooRequest().send();
  KJ_EXPECT(!promise.poll(waitScope));
  KJ_EXPECT(count == 1);
  KJ_EXPECT(fulfillerSlot != kj::none);

  // Dropping the capability should not destroy the server as long as the call is still
  // outstanding.
  {auto drop = kj::mv(cap);}

  KJ_EXPECT(!promise.poll(waitScope));
  KJ_EXPECT(count == 1);

  // Cancelling the call still should not destroy the server because the call is not marked to
  // allow cancellation. So the call should keep running.
  {auto drop = kj::mv(promise);}

  waitScope.poll();
  KJ_EXPECT(count == 1);

  // When the call completes, only then should the server be dropped.
  KJ_ASSERT_NONNULL(fulfillerSlot)->fulfill();

  waitScope.poll();
  KJ_EXPECT(count == 0);
}

RemotePromise<test::TestCallOrder::GetCallSequenceResults> getCallSequence(
    test::TestCallOrder::Client& client, uint expected) {
  auto req = client.getCallSequenceRequest();
  req.setExpected(expected);
  return req.send();
}

KJ_TEST("Two-hop embargo") {
  // Copied from `TEST(Rpc, Embargo)` in `rpc-test.c++`, adapted to involve a two-hop path through
  // a proxy. This tests what happens when disembargoes on multiple hops are happening in parallel.

  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  int callCount = 0, handleCount = 0;

  // Set up two two-party RPC connections in series. The middle node just proxies requests through.
  auto frontPipe = kj::newTwoWayPipe();
  auto backPipe = kj::newTwoWayPipe();
  TwoPartyClient tpClient(*frontPipe.ends[0]);
  TwoPartyClient proxyBack(*backPipe.ends[0]);
  TwoPartyClient proxyFront(*frontPipe.ends[1], proxyBack.bootstrap(), rpc::twoparty::Side::SERVER);
  TwoPartyClient tpServer(*backPipe.ends[1], kj::heap<TestMoreStuffImpl>(callCount, handleCount),
      rpc::twoparty::Side::SERVER);

  // Perform some logic that does a bunch of promise pipelining, including passing a capability
  // from the client to the server and back to the client, and making promise-pipelined calls on
  // that capability. This should exercise the promise resolution and disembargo code.
  auto client = tpClient.bootstrap().castAs<test::TestMoreStuff>();

  auto cap = test::TestCallOrder::Client(kj::heap<TestCallOrderImpl>());

  auto earlyCall = client.getCallSequenceRequest().send();

  auto echoRequest = client.echoRequest();
  echoRequest.setCap(cap);
  auto echo = echoRequest.send();

  auto pipeline = echo.getCap();

  auto call0 = getCallSequence(pipeline, 0);
  auto call1 = getCallSequence(pipeline, 1);

  earlyCall.wait(waitScope);

  auto call2 = getCallSequence(pipeline, 2);

  auto resolved = echo.wait(waitScope).getCap();

  auto call3 = getCallSequence(pipeline, 3);
  auto call4 = getCallSequence(pipeline, 4);
  auto call5 = getCallSequence(pipeline, 5);

  EXPECT_EQ(0, call0.wait(waitScope).getN());
  EXPECT_EQ(1, call1.wait(waitScope).getN());
  EXPECT_EQ(2, call2.wait(waitScope).getN());
  EXPECT_EQ(3, call3.wait(waitScope).getN());
  EXPECT_EQ(4, call4.wait(waitScope).getN());
  EXPECT_EQ(5, call5.wait(waitScope).getN());
}

class TestCallOrderImplAsPromise final: public test::TestCallOrder::Server {
  // This is an implementation of TestCallOrder that presents itself as a promise by implementing
  // `shortenPath()`, although it never resolves to anything (`shortenPath()` never completes).
  // This tests deeper code paths in promise resolution and embargo code.
public:
  template <typename... Params>
  TestCallOrderImplAsPromise(Params&&... params): inner(kj::fwd<Params>(params)...) {}

  kj::Promise<void> getCallSequence(GetCallSequenceContext context) override {
    return inner.getCallSequence(context);
  }

  kj::Maybe<kj::Promise<Capability::Client>> shortenPath() override {
    // Make this object appear to be a promise.
    return kj::Promise<Capability::Client>(kj::NEVER_DONE);
  }

private:
  TestCallOrderImpl inner;
};

KJ_TEST("Two-hop embargo") {
  // Same as above, but the eventual resolution is itself a promise. This verifies that
  // handleDisembargo() only waits for the target to resolve back to the capability that the
  // disembargo should reflect to, but not beyond that.

  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);

  int callCount = 0, handleCount = 0;

  // Set up two two-party RPC connections in series. The middle node just proxies requests through.
  auto frontPipe = kj::newTwoWayPipe();
  auto backPipe = kj::newTwoWayPipe();
  TwoPartyClient tpClient(*frontPipe.ends[0]);
  TwoPartyClient proxyBack(*backPipe.ends[0]);
  TwoPartyClient proxyFront(*frontPipe.ends[1], proxyBack.bootstrap(), rpc::twoparty::Side::SERVER);
  TwoPartyClient tpServer(*backPipe.ends[1], kj::heap<TestMoreStuffImpl>(callCount, handleCount),
      rpc::twoparty::Side::SERVER);

  // Perform some logic that does a bunch of promise pipelining, including passing a capability
  // from the client to the server and back to the client, and making promise-pipelined calls on
  // that capability. This should exercise the promise resolution and disembargo code.
  auto client = tpClient.bootstrap().castAs<test::TestMoreStuff>();

  auto cap = test::TestCallOrder::Client(kj::heap<TestCallOrderImplAsPromise>());

  auto earlyCall = client.getCallSequenceRequest().send();

  auto echoRequest = client.echoRequest();
  echoRequest.setCap(cap);
  auto echo = echoRequest.send();

  auto pipeline = echo.getCap();

  auto call0 = getCallSequence(pipeline, 0);
  auto call1 = getCallSequence(pipeline, 1);

  earlyCall.wait(waitScope);

  auto call2 = getCallSequence(pipeline, 2);

  auto resolved = echo.wait(waitScope).getCap();

  auto call3 = getCallSequence(pipeline, 3);
  auto call4 = getCallSequence(pipeline, 4);
  auto call5 = getCallSequence(pipeline, 5);

  EXPECT_EQ(0, call0.wait(waitScope).getN());
  EXPECT_EQ(1, call1.wait(waitScope).getN());
  EXPECT_EQ(2, call2.wait(waitScope).getN());
  EXPECT_EQ(3, call3.wait(waitScope).getN());
  EXPECT_EQ(4, call4.wait(waitScope).getN());
  EXPECT_EQ(5, call5.wait(waitScope).getN());
}

}  // namespace
}  // namespace _
}  // namespace capnp
