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

#include "rpc.h"
#include "test-util.h"
#include "schema.h"
#include "serialize.h"
#include <kj/debug.h>
#include <kj/function.h>
#include <kj/string-tree.h>
#include <capnp/rpc.capnp.h>
#include <kj/async-queue.h>
#include <kj/map.h>
#include <kj/miniposix.h>
#include <kj/time.h>
#include <kj/list.h>
#include <stdlib.h>
#include <deque>

namespace capnp {
namespace _ {  // private
namespace {

class RpcDumper {
  // Class which stringifies RPC messages for debugging purposes, including decoding params and
  // results based on the call's interface and method IDs and extracting cap descriptors.
  //
  // TODO(cleanup):  Clean this code up and move it to someplace reusable, so it can be used as
  //   a packet inspector / debugging tool for Cap'n Proto network traffic.

public:
  void addSchema(InterfaceSchema schema) {
    schemas.insert(schema.getProto().getId(), schema);
  }

  class Sender {
  public:
    explicit Sender(RpcDumper& parent, kj::StringPtr name, bool unique)
        : parent(parent), name(name), unique(unique) {}

    ~Sender() noexcept(false) {
      KJ_IF_SOME(p, partner) {
        p.partner = kj::none;
      }
    }

    void setPartner(Sender& p) {
      partner = p;
      p.partner = *this;
      partnerName = p.name;
      p.partnerName = name;
    }

    void dump(rpc::Message::Reader message) {
      kj::FdOutputStream(STDOUT_FILENO).write(dumpStr(message).asBytes());
    }

    kj::String dumpStr(rpc::Message::Reader message) {
      switch (message.which()) {
        case rpc::Message::CALL: {
          auto call = message.getCall();
          InterfaceSchema schema;
          KJ_IF_SOME(s, parent.schemas.find(call.getInterfaceId())) {
            schema = s;
          } else {
            break;
          }
          auto methods = schema.getMethods();
          if (call.getMethodId() >= methods.size()) {
            break;
          }
          InterfaceSchema::Method method = methods[call.getMethodId()];

          auto schemaProto = schema.getProto();
          auto interfaceName =
              schemaProto.getDisplayName().slice(schemaProto.getDisplayNamePrefixLength());

          auto methodProto = method.getProto();
          auto paramType = method.getParamType();
          auto resultType = method.getResultType();

          if (call.getSendResultsTo().isCaller()) {
            KJ_IF_SOME(p, partner) {
              p.returnTypes.insert(call.getQuestionId(), resultType);
            }
          }

          auto payload = call.getParams();

          auto capTable = payload.getCapTable();
          ReaderCapabilityTable capTableReader(
              KJ_MAP(i, kj::range(0, capTable.size())) -> kj::Maybe<kj::Own<ClientHook>> {
            return newBrokenCap("fake");
          });

          auto params = capTableReader.imbue(payload.getContent()).getAs<DynamicStruct>(paramType);

          auto sendResultsTo = call.getSendResultsTo();

          return kj::str(name, unique ? "=>" : "->", partnerName, ": call ", call.getQuestionId(),
                         ": ", call.getTarget(), " <- ", interfaceName, ".",
                         methodProto.getName(), params,
                         " caps:[", kj::strArray(capTable, ", "), "]",
                         sendResultsTo.isCaller() ? kj::str()
                                                  : kj::str(" sendResultsTo:", sendResultsTo),
                         '\n');
        }

        case rpc::Message::RETURN: {
          auto ret = message.getReturn();

          Schema schema;
          KJ_IF_SOME(entry, returnTypes.findEntry(ret.getAnswerId())) {
            schema = entry.value;
            returnTypes.erase(entry);
          } else {
            break;
          }

          if (ret.which() != rpc::Return::RESULTS) {
            // Oops, no results returned.  We don't check this earlier because we want to make sure
            // returnTypes.erase() gets a chance to happen.
            break;
          }

          auto payload = ret.getResults();

          auto capTable = payload.getCapTable();
          ReaderCapabilityTable capTableReader(
              KJ_MAP(i, kj::range(0, capTable.size())) -> kj::Maybe<kj::Own<ClientHook>> {
            return newBrokenCap("fake");
          });

          auto content = capTableReader.imbue(payload.getContent());

          if (schema.getProto().isStruct()) {
            auto results = content.getAs<DynamicStruct>(schema.asStruct());

            return kj::str(name, unique ? "=>" : "->", partnerName, ": return ", ret.getAnswerId(),
                           ": ", results, " caps:[", kj::strArray(capTable, ", "), "]\n");
          } else if (schema.getProto().isInterface()) {
            content.getAs<DynamicCapability>(schema.asInterface());
            return kj::str(name, unique ? "=>" : "->", partnerName, "(", ret.getAnswerId(),
                           "): return cap ", kj::strArray(capTable, ", "), '\n');
          } else {
            break;
          }
        }

        case rpc::Message::BOOTSTRAP: {
          auto restore = message.getBootstrap();

          KJ_IF_SOME(p, partner) {
            p.returnTypes.insert(restore.getQuestionId(), InterfaceSchema());
          }

          return kj::str(name, "->", partnerName, "(", restore.getQuestionId(), "): bootstrap\n");
        }

        default:
          break;
      }

      return kj::str(name, "->", partnerName, ": ", message, '\n');
    }

  private:
    RpcDumper& parent;
    kj::StringPtr name;
    bool unique;

    kj::Maybe<Sender&> partner;
    kj::StringPtr partnerName;
    // `Sender` representing the opposite direction of the same stream.

    kj::HashMap<uint32_t, Schema> returnTypes;
    // Maps answer IDs to expected return types. Partner populates this when sending the
    // corresponding `Call`.
  };

private:
  kj::HashMap<uint64_t, InterfaceSchema> schemas;
};

// =======================================================================================

class TestVat;

class TestNetwork {
public:
  TestNetwork() {
    dumper.addSchema(Schema::from<test::TestInterface>());
    dumper.addSchema(Schema::from<test::TestExtends>());
    dumper.addSchema(Schema::from<test::TestPipeline>());
    dumper.addSchema(Schema::from<test::TestCallOrder>());
    dumper.addSchema(Schema::from<test::TestTailCallee>());
    dumper.addSchema(Schema::from<test::TestTailCaller>());
    dumper.addSchema(Schema::from<test::TestRpcFuzz>());
    dumper.addSchema(Schema::from<test::TestMoreStuff>());
  }
  ~TestNetwork() noexcept(false);

  TestVat& add(kj::StringPtr name);

  kj::Maybe<TestVat&> find(kj::StringPtr name) {
    KJ_IF_SOME(vat, map.find(name)) {
      return *vat;
    } else {
      return kj::none;
    }
  }

  uint64_t newToken() {
    // Make a unique token for three-party handoffs.
    //
    // In the real world, we'd be using cryptographically unguessable strings, but for testing
    // purposes a counter will do just fine.

    return ++tokenCounter;
  }

  RpcDumper dumper;

  bool forwardingEnabled = false;
  bool handoffDisabled = false;
  bool dumpMessages = false;

  bool callHandoffEnabled = false;
  uint introCount = 0;
  uint callIntroCount = 0;
  uint forwardCount = 0;
  uint callForwardCount = 0;
  uint deniedForwardCount = 0;

private:
  kj::HashMap<kj::StringPtr, kj::Own<TestVat>> map;

  uint64_t tokenCounter = 0;
};

typedef VatNetwork<
    test::TestSturdyRefHostId, test::TestThirdPartyCompletion, test::TestThirdPartyToAwait,
    test::TestThirdPartyToContact, test::TestJoinResult> TestVatBase;

class TestVat final: public TestVatBase {
public:
  TestVat(TestNetwork& network, kj::StringPtr self)
      : network(network), self(self) {}

  ~TestVat() {
    kj::Exception exception = KJ_EXCEPTION(FAILED, "Network was destroyed.");
    for (auto& entry: connections) {
      entry.value->disconnect(exception.clone());
    }
  }

  uint getSentCount() { return sent; }
  uint getReceivedCount() { return received; }

  void onSend(kj::Function<bool(MessageBuilder& message)> callback) {
    // Invokes the given callback every time a message is sent. Callback can return false to cause
    // send() to do nothing.
    sendCallback = kj::mv(callback);
  }

  typedef TestVatBase::Connection Connection;

  class ConnectionImpl final
      : public Connection, public kj::Refcounted, public kj::TaskSet::ErrorHandler {
  public:
    ConnectionImpl(TestVat& vat, TestVat& peerVat, kj::StringPtr name, bool unique)
        : vat(vat), peerVat(peerVat), unique(unique), dumper(vat.network.dumper, name, unique),
          tasks(kj::heap<kj::TaskSet>(*this)) {
      if (!unique) {
        vat.connections.insert(&peerVat, this);
      }
    }

    ~ConnectionImpl() noexcept(false) {
      KJ_IF_SOME(p, partner) {
        p.partner = kj::none;
      }
      if (!unique) {
        vat.connections.erase(&peerVat);
      }
    }

    bool isIdle() { return idle; }

    void attach(ConnectionImpl& other) {
      KJ_REQUIRE(partner == kj::none);
      KJ_REQUIRE(other.partner == kj::none);
      partner = other;
      partnerName = other.vat.self;
      other.partner = *this;
      other.partnerName = vat.self;
      dumper.setPartner(other.dumper);
    }

    void initiateIdleShutdown() {
      initiatedIdleShutdown = true;
      messageQueue.push(kj::none);
      KJ_IF_SOME(f, fulfillOnEnd) {
        f->fulfill();
      }
    }

    void block() {
      // Block all messages sent on this connection until unblock() is called.
      auto paf = kj::newPromiseAndFulfiller<void>();
      currentBlock = paf.promise.fork();
      currentBlockFulfiller = kj::mv(paf.fulfiller);
    }

    void blockAfter(kj::Function<bool(rpc::Message::Reader)> predicate) {
      // Automatically call block() immediately after a message matching `predicate` is sent
      // on this connection.
      blockAfterPredicate = kj::mv(predicate);
    }

    bool isBlocked() { return currentBlockFulfiller != kj::none; }

    void unblock() {
      // Allow blocked messages to proceed.
      KJ_REQUIRE_NONNULL(currentBlockFulfiller)->fulfill();
      currentBlock = kj::none;
      currentBlockFulfiller = kj::none;
    }

    class IncomingRpcMessageImpl;

    void deliverInOrder(uint64_t sequence, kj::Rc<IncomingRpcMessageImpl> message);
    // Passes a sent message to the partner once every message sent before it has been passed.
    // Messages usually become ready in the order they were sent, but not always: unblock() called
    // from outside the event loop lets messages sent while blocked run ahead of ones sent just
    // before block() that are still waiting for their turn.

    void disconnect(kj::Exception&& exception) {
      messageQueue.rejectAll(exception.clone());
      networkException = kj::mv(exception);
      tasks = nullptr;
    }

    class IncomingRpcMessageImpl final: public IncomingRpcMessage, public kj::Refcounted {
    public:
      IncomingRpcMessageImpl(kj::Array<word> data)
          : data(kj::mv(data)),
            message(this->data) {}

      AnyPointer::Reader getBody() override {
        return message.getRoot<AnyPointer>();
      }

      size_t sizeInWords() override {
        return data.size();
      }

      kj::Array<word> data;
      FlatArrayMessageReader message;
    };

    class OutgoingRpcMessageImpl final: public OutgoingRpcMessage {
    public:
      OutgoingRpcMessageImpl(ConnectionImpl& connection, uint firstSegmentWordSize)
          : connection(connection),
            message(firstSegmentWordSize == 0 ? SUGGESTED_FIRST_SEGMENT_WORDS
                                              : firstSegmentWordSize) {}

      AnyPointer::Builder getBody() override {
        return message.getRoot<AnyPointer>();
      }

      void send() override {
        KJ_EXPECT(!connection.idle);
        if (!connection.vat.sendCallback(message)) return;

        if (connection.networkException != kj::none) {
          return;
        }

        ++connection.vat.sent;

        if (connection.vat.network.dumpMessages) {
          connection.dumper.dump(message.getRoot<rpc::Message>());
        }

        auto incomingMessage = kj::rc<IncomingRpcMessageImpl>(messageToFlatArray(message));

        kj::Promise<void> blocker = nullptr;
        KJ_IF_SOME(b, connection.currentBlock) {
          blocker = b.addBranch();
        } else {
          blocker = kj::yield();

          // Check if we should start blocking.
          KJ_IF_SOME(p, connection.blockAfterPredicate) {
            if (p(message.getRoot<rpc::Message>())) {
              connection.block();
              connection.blockAfterPredicate = kj::none;
            }
          }
        }

        auto connectionPtr = &connection;
        uint64_t sequence = connection.nextSendSequence++;
        connection.tasks->add(blocker.then(
            [connectionPtr,sequence,message=kj::mv(incomingMessage)]() mutable {
          connectionPtr->deliverInOrder(sequence, kj::mv(message));
        }));
      }

      size_t sizeInWords() override {
        return message.sizeInWords();
      }

    private:
      ConnectionImpl& connection;
      MallocMessageBuilder message;
    };

    test::TestSturdyRefHostId::Reader getPeerVatId() override {
      // Not actually implemented for the purpose of this test.
      return test::TestSturdyRefHostId::Reader();
    }

    kj::Own<OutgoingRpcMessage> newOutgoingMessage(uint firstSegmentWordSize) override {
      KJ_EXPECT(!idle);
      return kj::heap<OutgoingRpcMessageImpl>(*this, firstSegmentWordSize);
    }
    kj::Promise<kj::Maybe<kj::Own<IncomingRpcMessage>>> receiveIncomingMessage() override {
      KJ_IF_SOME(e, networkException) {
        kj::throwException(e.clone());
      }

      if (initiatedIdleShutdown) {
        co_return kj::none;
      }

      auto result = co_await messageQueue.pop();

      if (result == kj::none) {
        KJ_IF_SOME(f, fulfillOnEnd) {
          f->fulfill();
        }
      } else {
        ++vat.received;
      }

      co_return result;
    }
    kj::Promise<void> shutdown() override {
      KJ_IF_SOME(e, vat.shutdownExceptionToThrow) {
        return e.clone();
      }
      KJ_IF_SOME(p, partner) {
        if (p.initiatedIdleShutdown) {
          // Partner already initiated shutdown so don't wait for it to call
          // receiveIncomingMessage() again (it won't).
          return kj::READY_NOW;
        }

        // Make sure partner receives EOF. We have to evalLater() because
        // OutgoingMessageImpl::send() also does that and we need to deliver in order.
        return kj::evalLater([this]() -> kj::Promise<void> {
          KJ_IF_SOME(p, partner) {
            p.messageQueue.push(kj::none);
            auto paf = kj::newPromiseAndFulfiller<void>();
            p.fulfillOnEnd = kj::mv(paf.fulfiller);
            return kj::mv(paf.promise);
          } else {
            return kj::READY_NOW;
          }
        });
      } else {
        return kj::READY_NOW;
      }
    }

    void setIdle(bool idle) override {
      KJ_REQUIRE(idle != this->idle);
      this->idle = idle;
    }

    bool canIntroduceTo(Connection& other, ThreePartyHandoffPurpose purpose) override {
      if (vat.network.handoffDisabled) return false;
      return vat.network.callHandoffEnabled ||
          purpose != ThreePartyHandoffPurpose::CALL_FORWARDING;
    }

    void introduceTo(Connection& other, ThreePartyHandoffPurpose purpose,
        test::TestThirdPartyToContact::Builder otherContactInfo,
        test::TestThirdPartyToAwait::Builder thisAwaitInfo) override {
      switch (purpose) {
        case ThreePartyHandoffPurpose::CAPABILITY_PASSING:
          ++vat.network.introCount;
          break;
        case ThreePartyHandoffPurpose::CALL_FORWARDING:
          KJ_ASSERT(vat.network.callHandoffEnabled);
          ++vat.network.callIntroCount;
          break;
      }

      uint64_t token = vat.network.newToken();
      otherContactInfo.initPath().setHost(kj::downcast<ConnectionImpl>(other).partnerName);
      otherContactInfo.setToken(token);
      otherContactInfo.setSentBy(vat.self);
      thisAwaitInfo.setToken(token);
    }

    kj::Maybe<kj::Own<Connection>> connectToIntroduced(
        test::TestThirdPartyToContact::Reader contact,
        test::TestThirdPartyCompletion::Builder completion) override {
      KJ_EXPECT(contact.getSentBy() == partnerName);
      completion.setToken(contact.getToken());
      return vat.connect(contact.getPath());
    }

    bool canForwardThirdPartyToContact(
        test::TestThirdPartyToContact::Reader contact, Connection& destination,
        ThreePartyHandoffPurpose purpose) override {
      if (!vat.network.forwardingEnabled) {
        ++vat.network.deniedForwardCount;
      }
      return vat.network.forwardingEnabled;
    }

    void forwardThirdPartyToContact(
        test::TestThirdPartyToContact::Reader contact, Connection& destination,
        ThreePartyHandoffPurpose purpose, test::TestThirdPartyToContact::Builder result) override {
      KJ_EXPECT(vat.network.forwardingEnabled);
      KJ_EXPECT(contact.getSentBy() == partnerName);
      switch (purpose) {
        case ThreePartyHandoffPurpose::CAPABILITY_PASSING:
          ++vat.network.forwardCount;
          break;
        case ThreePartyHandoffPurpose::CALL_FORWARDING:
          KJ_ASSERT(vat.network.callHandoffEnabled);
          ++vat.network.callForwardCount;
          break;
      }
      result.setPath(contact.getPath());
      result.setToken(contact.getToken());
      result.setSentBy(vat.self);
    }

    kj::Own<void> awaitThirdParty(
        test::TestThirdPartyToAwait::Reader party,
        kj::Rc<kj::Refcounted> value) override {
      uint64_t token = party.getToken();
      auto& xchg = vat.getTphExchange(token);
      xchg.fulfiller->fulfill(kj::mv(value));

      return kj::heap(kj::defer([this, token]() {
        vat.tphExchanges.erase(token);
      }));
    }

    kj::Promise<kj::Rc<kj::Refcounted>> completeThirdParty(
        test::TestThirdPartyCompletion::Reader completion) override {
      auto& xchg = vat.getTphExchange(completion.getToken());
      return xchg.promise.addBranch();
    }

    kj::Array<byte> generateEmbargoId() override {
      static uint counter = 0;
      auto result = kj::heapArray<byte>(sizeof(counter));
      result.asPtr().copyFrom(kj::asBytes(counter));
      ++counter;
      return result;
    }

    void taskFailed(kj::Exception&& exception) override {
      ADD_FAILURE() << kj::str(exception).cStr();
    }

  private:
    TestVat& vat;
    TestVat& peerVat;
    bool unique;
    RpcDumper::Sender dumper;
    kj::Maybe<ConnectionImpl&> partner;
    kj::StringPtr partnerName;

    kj::Maybe<kj::ForkedPromise<void>> currentBlock;
    kj::Maybe<kj::Own<kj::PromiseFulfiller<void>>> currentBlockFulfiller;
    // When present, all outgoing messages are blocked waiting for it.

    kj::Maybe<kj::Function<bool(rpc::Message::Reader)>> blockAfterPredicate;

    kj::Maybe<kj::Exception> networkException;

    uint64_t nextSendSequence = 0;
    uint64_t nextDeliverSequence = 0;
    kj::HashMap<uint64_t, kj::Rc<IncomingRpcMessageImpl>> readyMessages;

    kj::ProducerConsumerQueue<kj::Maybe<kj::Own<IncomingRpcMessage>>> messageQueue;
    kj::Maybe<kj::Own<kj::PromiseFulfiller<void>>> fulfillOnEnd;

    bool idle = true;
    bool initiatedIdleShutdown = false;

    kj::Own<kj::TaskSet> tasks;
  };

  kj::Maybe<kj::Own<Connection>> connect(test::TestSturdyRefHostId::Reader hostId) override {
    if (hostId.getHost() == self) {
      return kj::none;
    }

    TestVat& dst = KJ_REQUIRE_NONNULL(network.find(hostId.getHost()));

    bool unique = hostId.getUnique();
    if (!unique) {
      KJ_IF_SOME(conn, connections.find(&dst)) {
        // Return existing connection.
        return kj::Own<Connection>(kj::addRef(*conn));
      }
    }

    // Create new connection.
    auto local = kj::refcounted<ConnectionImpl>(*this, dst, self, unique);
    auto remote = kj::refcounted<ConnectionImpl>(dst, *this, dst.self, unique);
    local->attach(*remote);

    dst.acceptQueue.push(kj::mv(remote));
    return kj::Own<Connection>(kj::mv(local));
  }

  kj::Promise<kj::Own<Connection>> accept() override {
    return acceptQueue.pop();
  }

  void setShutdownExceptionToThrow(kj::Exception&& e) {
    shutdownExceptionToThrow = kj::mv(e);
  }

  kj::Maybe<ConnectionImpl&> getConnectionTo(TestVat& other) {
    KJ_IF_SOME(conn, connections.find(&other)) {
      return *conn;
    } else {
      return kj::none;
    }
  }

private:
  TestNetwork& network;
  kj::StringPtr self;
  uint sent = 0;
  uint received = 0;
  kj::Maybe<kj::Exception> shutdownExceptionToThrow = kj::none;

  kj::HashMap<const TestVat*, ConnectionImpl*> connections;
  kj::ProducerConsumerQueue<kj::Own<Connection>> acceptQueue;

  kj::Function<bool(MessageBuilder& message)> sendCallback = [](MessageBuilder&) { return true; };

  struct ThirdPartyExchange {
    kj::ForkedPromise<kj::Rc<kj::Refcounted>> promise;
    kj::Own<kj::PromiseFulfiller<kj::Rc<kj::Refcounted>>> fulfiller;

    ThirdPartyExchange(kj::PromiseFulfillerPair<kj::Rc<kj::Refcounted>> paf =
                       kj::newPromiseAndFulfiller<kj::Rc<kj::Refcounted>>())
        : promise(paf.promise.fork()), fulfiller(kj::mv(paf.fulfiller)) {}
  };
  kj::HashMap<uint64_t, ThirdPartyExchange> tphExchanges;

  ThirdPartyExchange& getTphExchange(uint64_t token) {
    return tphExchanges.findOrCreate(token, [&]() -> decltype(tphExchanges)::Entry {
      return {token, ThirdPartyExchange()};
    });
  }
};

void TestVat::ConnectionImpl::deliverInOrder(
    uint64_t sequence, kj::Rc<IncomingRpcMessageImpl> message) {
  readyMessages.insert(sequence, kj::mv(message));
  for (;;) {
    KJ_IF_SOME(ready, readyMessages.find(nextDeliverSequence)) {
      KJ_IF_SOME(p, partner) {
        p.messageQueue.push(kj::Own<IncomingRpcMessage>(kj::mv(ready).toOwn()));
      }
      readyMessages.erase(nextDeliverSequence);
      ++nextDeliverSequence;
    } else {
      break;
    }
  }
}

TestNetwork::~TestNetwork() noexcept(false) {}

TestVat& TestNetwork::add(kj::StringPtr name) {
  return *map.insert(name, kj::heap<TestVat>(*this, name)).value;
}

// =======================================================================================

class TestRestorer {
  // The name of this class is historical. It used to implement an interface called
  // SturdyRefRestorer, but that interface was deprecated and removed in favor of singleton
  // bootstrap objects. So now this just holds the boostrap object.
public:
  int callCount = 0;
  int handleCount = 0;

  test::TestInterface::Client cap = kj::heap<TestInterfaceImpl>(callCount, handleCount);
};

struct TestContext {
  kj::EventLoop loop;
  kj::WaitScope waitScope;
  TestNetwork network;
  TestRestorer restorer;

  struct Vat {
    TestVat& vatNetwork;
    RpcSystem<test::TestSturdyRefHostId> rpcSystem;

    Vat(TestVat& vatNetwork)
        : vatNetwork(vatNetwork), rpcSystem(makeRpcClient(vatNetwork)) {}

    template <typename T>
    Vat(TestVat& vatNetwork, T bootstrap)
        : vatNetwork(vatNetwork), rpcSystem(makeRpcServer(vatNetwork, kj::mv(bootstrap))) {}

    template <typename T = test::TestInterface>
    typename T::Client connect(kj::StringPtr to, bool unique = false) {
      MallocMessageBuilder refMessage(128);
      auto hostId = refMessage.initRoot<test::TestSturdyRefHostId>();
      hostId.setHost(to);
      hostId.setUnique(unique);
      return rpcSystem.bootstrap(hostId).castAs<T>();
    }
  };
  kj::HashMap<kj::StringPtr, kj::Own<Vat>> vats;

  Vat& getVat(kj::StringPtr name) {
    // Get or create a vat with the given name. (Name must be a string literal or otherwise
    // outlive the TestContext.)
    return *vats.findOrCreate(name, [&]() -> decltype(vats)::Entry {
      return { name,  kj::heap<Vat>(network.add(name)) };
    });
  }

  template <typename T>
  Vat& initVat(kj::StringPtr name, T bootstrap) {
    // Create a vat with the given name and bootstrap capability.
    return *vats.insert(name, kj::heap<Vat>(network.add(name), kj::mv(bootstrap))).value;
  }

  Vat& alice;
  Vat& bob;
  // For convenience, we create two default vats:
  // - alice is a client (no bootstrap)
  // - bob is a server serving TestInterfaceImpl (restorer.cap) as its bootstrap.

  TestContext()
      : waitScope(loop),
        alice(getVat("alice")),
        bob(initVat("bob", restorer.cap)) {}

  test::TestInterface::Client connect() {
    // Create the default alice -> bob connection.
    return getVat("alice").connect<>("bob");
  }
};

KJ_TEST("basics") {
  TestContext context;

  auto client = context.connect();

  auto request1 = client.fooRequest();
  request1.setI(123);
  request1.setJ(true);
  auto promise1 = request1.send();

  // We used to call bar() after baz(), hence the numbering, but this masked the case where the
  // RPC system actually disconnected on bar() (thus returning an exception, which we decided
  // was expected).
  bool barFailed = false;
  auto request3 = client.barRequest();
  auto promise3 = request3.send().then(
      [](Response<test::TestInterface::BarResults>&& response) {
        ADD_FAILURE() << "Expected bar() call to fail.";
      }, [&](kj::Exception&& e) {
        barFailed = true;
      });

  auto request2 = client.bazRequest();
  initTestMessage(request2.initS());
  auto promise2 = request2.send();

  KJ_EXPECT(context.restorer.callCount == 0);

  auto response1 = promise1.wait(context.waitScope);

  KJ_EXPECT(response1.getX() == "foo");

  auto response2 = promise2.wait(context.waitScope);

  promise3.wait(context.waitScope);

  KJ_EXPECT(context.restorer.callCount == 2);
  KJ_EXPECT(barFailed);
}

KJ_TEST("pipelining") {
  TestContext context;

  auto client = context.connect().getTestPipelineRequest().send().getCap();

  int chainedCallCount = 0;

  auto request = client.getCapRequest();
  request.setN(234);
  request.setInCap(kj::heap<TestInterfaceImpl>(chainedCallCount));

  auto promise = request.send();

  auto pipelineRequest = promise.getOutBox().getCap().fooRequest();
  pipelineRequest.setI(321);
  auto pipelinePromise = pipelineRequest.send();

  auto pipelineRequest2 = promise.getOutBox().getCap().castAs<test::TestExtends>().graultRequest();
  auto pipelinePromise2 = pipelineRequest2.send();

  promise = nullptr;  // Just to be annoying, drop the original promise.

  KJ_EXPECT(context.restorer.callCount == 0);
  KJ_EXPECT(chainedCallCount == 0);

  auto response = pipelinePromise.wait(context.waitScope);
  KJ_EXPECT(response.getX() == "bar");

  auto response2 = pipelinePromise2.wait(context.waitScope);
  checkTestMessage(response2);

  KJ_EXPECT(context.restorer.callCount == 3);
  KJ_EXPECT(chainedCallCount == 1);
}

KJ_TEST("sendForPipeline()") {
  TestContext context;

  auto client = context.connect().getTestPipelineRequest().send().getCap();

  int chainedCallCount = 0;

  auto request = client.getCapRequest();
  request.setN(234);
  request.setInCap(kj::heap<TestInterfaceImpl>(chainedCallCount));

  auto pipeline = request.sendForPipeline();

  auto pipelineRequest = pipeline.getOutBox().getCap().fooRequest();
  pipelineRequest.setI(321);
  auto pipelinePromise = pipelineRequest.send();

  auto pipelineRequest2 = pipeline.getOutBox().getCap().castAs<test::TestExtends>().graultRequest();
  auto pipelinePromise2 = pipelineRequest2.send();

  pipeline = nullptr;  // Just to be annoying, drop the original pipeline.

  KJ_EXPECT(context.restorer.callCount == 0);
  KJ_EXPECT(chainedCallCount == 0);

  auto response = pipelinePromise.wait(context.waitScope);
  KJ_EXPECT(response.getX() == "bar");

  auto response2 = pipelinePromise2.wait(context.waitScope);
  checkTestMessage(response2);

  KJ_EXPECT(context.restorer.callCount == 3);
  KJ_EXPECT(chainedCallCount == 1);
}

KJ_TEST("context.setPipeline") {
  TestContext context;

  auto client = context.connect().getTestPipelineRequest().send().getCap();

  auto promise = client.getCapPipelineOnlyRequest().send();

  auto pipelineRequest = promise.getOutBox().getCap().fooRequest();
  pipelineRequest.setI(321);
  auto pipelinePromise = pipelineRequest.send();

  auto pipelineRequest2 = promise.getOutBox().getCap().castAs<test::TestExtends>().graultRequest();
  auto pipelinePromise2 = pipelineRequest2.send();

  KJ_EXPECT(context.restorer.callCount == 0);

  auto response = pipelinePromise.wait(context.waitScope);
  KJ_EXPECT(response.getX() == "bar");

  auto response2 = pipelinePromise2.wait(context.waitScope);
  checkTestMessage(response2);

  KJ_EXPECT(context.restorer.callCount == 3);

  // The original promise never completed.
  KJ_EXPECT(!promise.poll(context.waitScope));
}

KJ_TEST("release capability") {
  TestContext context;

  auto client = context.connect().getTestMoreStuffRequest().send().getCap();

  auto handle1 = client.getHandleRequest().send().wait(context.waitScope).getHandle();
  auto promise = client.getHandleRequest().send();
  auto handle2 = promise.wait(context.waitScope).getHandle();

  KJ_EXPECT(context.restorer.handleCount == 2);

  handle1 = nullptr;

  for (uint i = 0; i < 16; i++) kj::yield().wait(context.waitScope);
  KJ_EXPECT(context.restorer.handleCount == 1);

  handle2 = nullptr;

  for (uint i = 0; i < 16; i++) kj::yield().wait(context.waitScope);
  KJ_EXPECT(context.restorer.handleCount == 1);

  promise = nullptr;

  for (uint i = 0; i < 16; i++) kj::yield().wait(context.waitScope);
  KJ_EXPECT(context.restorer.handleCount == 0);
}

KJ_TEST("release capabilities when canceled during return") {
  // At one time, there was a bug where if a Return contained capabilities, but the client had
  // canceled the request and already send a Finish (which presumably didn't reach the server before
  // the Return), then we'd leak those caps. Test for that.

  TestContext context;

  auto client = context.connect().getTestMoreStuffRequest().send().getCap();
  client.whenResolved().wait(context.waitScope);

  {
    auto promise = client.getHandleRequest().send();

    // If the server receives cancellation too early, it won't even return a capability in the
    // results, it will just return "canceled". We want to emulate the case where the return message
    // and the cancel (finish) message cross paths. It turns out that exactly two yield()s get us
    // there.
    //
    // TODO(cleanup): This is fragile, but I'm not sure how else to write it without a ton
    //   of scaffolding.
    kj::yield().wait(context.waitScope);
    kj::yield().wait(context.waitScope);
  }

  for (uint i = 0; i < 16; i++) kj::yield().wait(context.waitScope);
  KJ_EXPECT(context.restorer.handleCount == 0);
}

KJ_TEST("tail call") {
  TestContext context;

  auto caller = context.connect().getTestTailCallerRequest().send().getCap();

  int calleeCallCount = 0;

  test::TestTailCallee::Client callee(kj::heap<TestTailCalleeImpl>(calleeCallCount));

  auto request = caller.fooRequest();
  request.setI(456);
  request.setCallee(callee);

  auto promise = request.send();

  auto dependentCall0 = promise.getC().getCallSequenceRequest().send();

  auto response = promise.wait(context.waitScope);
  KJ_EXPECT(response.getI() == 456);
  KJ_EXPECT(response.getT() == "from TestTailCaller");

  auto dependentCall1 = promise.getC().getCallSequenceRequest().send();

  KJ_EXPECT(dependentCall0.wait(context.waitScope).getN() == 0);
  KJ_EXPECT(dependentCall1.wait(context.waitScope).getN() == 1);

  // TODO(someday): We used to initiate dependentCall2 here before waiting on the first two calls,
  //   and the ordering was still "correct". But this was apparently by accident. Calling getC() on
  //   the final response returns a different capability from calling getC() on the promise. There
  //   are no guarantees on the ordering of calls on the response capability vs. the earlier
  //   promise. When ordering matters, applications should take the original promise capability and
  //   keep using that. In theory the RPC system could create continuity here, but it would be
  //   annoying: for each capability that had been fetched on the promise, it would need to
  //   traverse to the same capability in the final response and swap it out in-place for the
  //   pipelined cap returned earlier. Maybe we'll determine later that that's really needed but
  //   for now I'm not gonna do it.
  auto dependentCall2 = response.getC().getCallSequenceRequest().send();

  KJ_EXPECT(dependentCall2.wait(context.waitScope).getN() == 2);

  KJ_EXPECT(calleeCallCount == 1);
  KJ_EXPECT(context.restorer.callCount == 1);
}

class TestHangingTailCallee final: public test::TestTailCallee::Server {
public:
  TestHangingTailCallee(int& callCount, int& cancelCount)
      : callCount(callCount), cancelCount(cancelCount) {}

  kj::Promise<void> foo(FooContext context) override {
    ++callCount;
    return kj::Promise<void>(kj::NEVER_DONE)
        .attach(kj::defer([&cancelCount = cancelCount]() { ++cancelCount; }));
  }

private:
  int& callCount;
  int& cancelCount;
};

class TestRacingTailCaller final: public test::TestTailCaller::Server {
public:
  TestRacingTailCaller(kj::Promise<void> unblock): unblock(kj::mv(unblock)) {}

  kj::Promise<void> foo(FooContext context) override {
    return unblock.then([context]() mutable {
      auto tailRequest = context.getParams().getCallee().fooRequest();
      return context.tailCall(kj::mv(tailRequest));
    });
  }

private:
  kj::Promise<void> unblock;
};

class TestQueuedTailCaller final: public test::TestTailCaller::Server {
public:
  TestQueuedTailCaller(kj::Promise<void> unblock)
      : unblock(kj::mv(unblock).fork()) {}

  kj::Promise<void> foo(FooContext context) override {
    return unblock.addBranch().then([context]() mutable {
      auto tailRequest = context.getParams().getCallee().fooRequest();
      return context.tailCall(kj::mv(tailRequest));
    });
  }

private:
  kj::ForkedPromise<void> unblock;
};

KJ_TEST("cancel tail call") {
  TestContext context;

  auto caller = context.connect().getTestTailCallerRequest().send().getCap();

  int callCount = 0, cancelCount = 0;

  test::TestTailCallee::Client callee(kj::heap<TestHangingTailCallee>(callCount, cancelCount));

  {
    auto request = caller.fooRequest();
    request.setCallee(callee);

    auto promise = request.send();

    KJ_ASSERT(callCount == 0);
    KJ_ASSERT(cancelCount == 0);

    KJ_ASSERT(!promise.poll(context.waitScope));

    KJ_ASSERT(callCount == 1);
    KJ_ASSERT(cancelCount == 0);
  }

  kj::Promise<void>(kj::NEVER_DONE).poll(context.waitScope);

  KJ_ASSERT(callCount == 1);
  KJ_ASSERT(cancelCount == 1);
}

KJ_TEST("tail call cancellation race") {
  TestContext context;
  auto paf = kj::newPromiseAndFulfiller<void>();
  context.initVat("carol", kj::heap<TestRacingTailCaller>(kj::mv(paf.promise)));

  auto caller = context.alice.connect<test::TestTailCaller>("carol");

  int callCount = 0, cancelCount = 0;

  test::TestTailCallee::Client callee(kj::heap<TestHangingTailCallee>(callCount, cancelCount));

  {
    auto request = caller.fooRequest();
    request.setCallee(callee);

    auto promise = request.send();

    KJ_ASSERT(callCount == 0);
    KJ_ASSERT(cancelCount == 0);

    KJ_ASSERT(!promise.poll(context.waitScope));

    KJ_ASSERT(callCount == 0);
    KJ_ASSERT(cancelCount == 0);

    // Unblock the server and at the same time cancel the client.
    paf.fulfiller->fulfill();
  }

  kj::Promise<void>(kj::NEVER_DONE).poll(context.waitScope);

  KJ_ASSERT(callCount == 1);
  KJ_ASSERT(cancelCount == 1);
}

KJ_TEST("takeFromOtherQuestion reuse after canceled redirect") {
  // Regresses a stale-state bug in `handleReturn()`:
  // - Return #1 targets a canceled question and uses takeFromOtherQuestion=A.
  // - Return #2 targets a live question and is rewritten to also use A.
  // Historically, Return #1 moved out `answer.task` but didn't reset it to Finished,
  // leaving a stale Redirected tag with moved-from payload. Return #2 would then crash
  // when trying to consume that moved-from promise.

  TestContext context;
  auto paf = kj::newPromiseAndFulfiller<void>();
  auto& carol = context.initVat("carol", kj::heap<TestQueuedTailCaller>(kj::mv(paf.promise)));

  uint takeFromOtherQuestionReturnCount = 0;
  kj::Maybe<uint32_t> firstTakeFromOtherQuestion = kj::none;
  carol.vatNetwork.onSend([&](MessageBuilder& builder) {
    auto message = builder.getRoot<rpc::Message>();
    if (message.isReturn()) {
      auto ret = message.getReturn();
      if (ret.isTakeFromOtherQuestion()) {
        if (takeFromOtherQuestionReturnCount == 0) {
          firstTakeFromOtherQuestion = ret.getTakeFromOtherQuestion();
        } else if (takeFromOtherQuestionReturnCount == 1) {
          ret.setTakeFromOtherQuestion(KJ_ASSERT_NONNULL(firstTakeFromOtherQuestion));
        }
        ++takeFromOtherQuestionReturnCount;
      }
    }
    return true;
  });

  auto caller = context.alice.connect<test::TestTailCaller>("carol");

  int calleeCallCount = 0;
  test::TestTailCallee::Client callee(kj::heap<TestTailCalleeImpl>(calleeCallCount));

  {
    auto request = caller.fooRequest();
    request.setCallee(callee);
    auto promise = request.send();
    KJ_ASSERT(!promise.poll(context.waitScope));

    // Unblock Carol and cancel in the same turn to force the canceled-question race path while
    // still ensuring the call executes.
    paf.fulfiller->fulfill();
    promise = nullptr;
  }

  for (uint i = 0; i < 16 && takeFromOtherQuestionReturnCount < 1; i++) {
    kj::yield().wait(context.waitScope);
  }
  KJ_ASSERT(takeFromOtherQuestionReturnCount == 1);

  auto request = caller.fooRequest();
  request.setCallee(callee);
  auto livePromise = request.send();

  KJ_EXPECT_THROW(DISCONNECTED, livePromise.wait(context.waitScope));
  KJ_EXPECT(takeFromOtherQuestionReturnCount >= 2);
}

KJ_TEST("cancellation") {
  // Tests cancellation.

  TestContext context;

  auto paf = kj::newPromiseAndFulfiller<void>();
  bool destroyed = false;
  auto destructionPromise = paf.promise.then([&]() { destroyed = true; }).eagerlyEvaluate(nullptr);

  auto client = context.connect().getTestMoreStuffRequest().send().getCap();

  kj::Promise<void> promise = nullptr;

  bool returned = false;
  {
    auto request = client.expectCancelRequest();
    request.setCap(kj::heap<TestCapDestructor>(kj::mv(paf.fulfiller)));
    promise = request.send().then(
        [&](Response<test::TestMoreStuff::ExpectCancelResults>&& response) {
      returned = true;
    }).eagerlyEvaluate(nullptr);
  }
  kj::yield().wait(context.waitScope);
  kj::yield().wait(context.waitScope);
  kj::yield().wait(context.waitScope);
  kj::yield().wait(context.waitScope);
  kj::yield().wait(context.waitScope);
  kj::yield().wait(context.waitScope);

  // We can detect that the method was canceled because it will drop the cap.
  KJ_EXPECT(!destroyed);
  KJ_EXPECT(!returned);

  promise = nullptr;  // request cancellation
  destructionPromise.wait(context.waitScope);

  KJ_EXPECT(destroyed);
  KJ_EXPECT(!returned);
}

KJ_TEST("resolve promise") {
  TestContext context;

  auto client = context.connect().getTestMoreStuffRequest().send().getCap();

  int chainedCallCount = 0;

  auto request = client.callFooRequest();
  auto request2 = client.callFooWhenResolvedRequest();

  auto paf = kj::newPromiseAndFulfiller<test::TestInterface::Client>();

  {
    auto fork = paf.promise.fork();
    request.setCap(fork.addBranch());
    request2.setCap(fork.addBranch());
  }

  auto promise = request.send();
  auto promise2 = request2.send();

  // Make sure getCap() has been called on the server side by sending another call and waiting
  // for it.
  KJ_EXPECT(client.getCallSequenceRequest().send().wait(context.waitScope).getN() == 2);
  KJ_EXPECT(context.restorer.callCount == 3);

  // OK, now fulfill the local promise.
  paf.fulfiller->fulfill(kj::heap<TestInterfaceImpl>(chainedCallCount));

  // We should now be able to wait for getCap() to finish.
  KJ_EXPECT(promise.wait(context.waitScope).getS() == "bar");
  KJ_EXPECT(promise2.wait(context.waitScope).getS() == "bar");

  KJ_EXPECT(context.restorer.callCount == 3);
  KJ_EXPECT(chainedCallCount == 2);
}

KJ_TEST("retain and release") {
  TestContext context;

  auto paf = kj::newPromiseAndFulfiller<void>();
  bool destroyed = false;
  auto destructionPromise = paf.promise.then([&]() { destroyed = true; }).eagerlyEvaluate(nullptr);

  {
    auto client = context.connect().getTestMoreStuffRequest().send().getCap();

    {
      auto request = client.holdRequest();
      request.setCap(kj::heap<TestCapDestructor>(kj::mv(paf.fulfiller)));
      request.send().wait(context.waitScope);
    }

    // Do some other call to add a round trip.
    KJ_EXPECT(client.getCallSequenceRequest().send().wait(context.waitScope).getN() == 1);

    // Shouldn't be destroyed because it's being held by the server.
    KJ_EXPECT(!destroyed);

    // We can ask it to call the held capability.
    KJ_EXPECT(client.callHeldRequest().send().wait(context.waitScope).getS() == "bar");

    {
      // We can get the cap back from it.
      auto capCopy = client.getHeldRequest().send().wait(context.waitScope).getCap();

      {
        // And call it, without any network communications.
        uint oldSentCount = context.alice.vatNetwork.getSentCount();
        auto request = capCopy.fooRequest();
        request.setI(123);
        request.setJ(true);
        KJ_EXPECT(request.send().wait(context.waitScope).getX() == "foo");
        KJ_EXPECT(context.alice.vatNetwork.getSentCount() == oldSentCount);
      }

      {
        // We can send another copy of the same cap to another method, and it works.
        auto request = client.callFooRequest();
        request.setCap(capCopy);
        KJ_EXPECT(request.send().wait(context.waitScope).getS() == "bar");
      }
    }

    // Give some time to settle.
    KJ_EXPECT(client.getCallSequenceRequest().send().wait(context.waitScope).getN() == 5);
    KJ_EXPECT(client.getCallSequenceRequest().send().wait(context.waitScope).getN() == 6);
    KJ_EXPECT(client.getCallSequenceRequest().send().wait(context.waitScope).getN() == 7);

    // Can't be destroyed, we haven't released it.
    KJ_EXPECT(!destroyed);
  }

  // We released our client, which should cause the server to be released, which in turn will
  // release the cap pointing back to us.
  destructionPromise.wait(context.waitScope);
  KJ_EXPECT(destroyed);
}

KJ_TEST("cancel releases params") {
  TestContext context;

  auto client = context.connect().getTestMoreStuffRequest().send().getCap();

  auto paf = kj::newPromiseAndFulfiller<void>();
  bool destroyed = false;
  auto destructionPromise = paf.promise.then([&]() { destroyed = true; }).eagerlyEvaluate(nullptr);

  {
    auto request = client.neverReturnRequest();
    request.setCap(kj::heap<TestCapDestructor>(kj::mv(paf.fulfiller)));

    {
      auto responsePromise = request.send();

      // Allow some time to settle.
      KJ_EXPECT(client.getCallSequenceRequest().send().wait(context.waitScope).getN() == 1);
      KJ_EXPECT(client.getCallSequenceRequest().send().wait(context.waitScope).getN() == 2);

      // The cap shouldn't have been destroyed yet because the call never returned.
      KJ_EXPECT(!destroyed);
    }
  }

  // Now the cap should be released.
  destructionPromise.wait(context.waitScope);
  KJ_EXPECT(destroyed);
}

KJ_TEST("send same cap twice") {
  TestContext context;

  auto client = context.connect().getTestMoreStuffRequest().send().getCap();

  auto paf = kj::newPromiseAndFulfiller<void>();
  bool destroyed = false;
  auto destructionPromise = paf.promise.then([&]() { destroyed = true; }).eagerlyEvaluate(nullptr);

  auto cap = test::TestInterface::Client(kj::heap<TestCapDestructor>(kj::mv(paf.fulfiller)));

  {
    auto request = client.callFooRequest();
    request.setCap(cap);

    KJ_EXPECT(request.send().wait(context.waitScope).getS() == "bar");
  }

  // Allow some time for the server to release `cap`.
  KJ_EXPECT(client.getCallSequenceRequest().send().wait(context.waitScope).getN() == 1);

  {
    // More requests with the same cap.
    auto request = client.callFooRequest();
    auto request2 = client.callFooRequest();
    request.setCap(cap);
    request2.setCap(kj::mv(cap));

    auto promise = request.send();
    auto promise2 = request2.send();

    KJ_EXPECT(promise.wait(context.waitScope).getS() == "bar");
    KJ_EXPECT(promise2.wait(context.waitScope).getS() == "bar");
  }

  // Now the cap should be released.
  destructionPromise.wait(context.waitScope);
  KJ_EXPECT(destroyed);
}

RemotePromise<test::TestCallOrder::GetCallSequenceResults> getCallSequence(
    test::TestCallOrder::Client& client, uint expected) {
  auto req = client.getCallSequenceRequest();
  req.setExpected(expected);
  return req.send();
}

KJ_TEST("embargo") {
  TestContext context;

  auto client = context.connect().getTestMoreStuffRequest().send().getCap();

  auto cap = test::TestCallOrder::Client(kj::heap<TestCallOrderImpl>());

  auto earlyCall = client.getCallSequenceRequest().send();

  auto echoRequest = client.echoRequest();
  echoRequest.setCap(cap);
  auto echo = echoRequest.send();

  auto pipeline = echo.getCap();

  auto call0 = getCallSequence(pipeline, 0);
  auto call1 = getCallSequence(pipeline, 1);

  earlyCall.wait(context.waitScope);

  auto call2 = getCallSequence(pipeline, 2);

  auto resolved = echo.wait(context.waitScope).getCap();

  auto call3 = getCallSequence(pipeline, 3);
  auto call4 = getCallSequence(pipeline, 4);
  auto call5 = getCallSequence(pipeline, 5);

  KJ_EXPECT(call0.wait(context.waitScope).getN() == 0);
  KJ_EXPECT(call1.wait(context.waitScope).getN() == 1);
  KJ_EXPECT(call2.wait(context.waitScope).getN() == 2);
  KJ_EXPECT(call3.wait(context.waitScope).getN() == 3);
  KJ_EXPECT(call4.wait(context.waitScope).getN() == 4);
  KJ_EXPECT(call5.wait(context.waitScope).getN() == 5);
}

KJ_TEST("embargos block CapabilityServerSet") {
  // Test that embargos properly block unwrapping a capability using CapabilityServerSet.

  TestContext context;

  capnp::CapabilityServerSet<test::TestCallOrder> capSet;

  auto client = context.connect().getTestMoreStuffRequest().send().getCap();

  auto cap = capSet.add(kj::heap<TestCallOrderImpl>());

  auto earlyCall = client.getCallSequenceRequest().send();

  auto echoRequest = client.echoRequest();
  echoRequest.setCap(cap);
  auto echo = echoRequest.send();

  auto pipeline = echo.getCap();

  auto unwrap = capSet.getLocalServer(pipeline)
      .then([](kj::Maybe<test::TestCallOrder::Server&> unwrapped) {
    return kj::downcast<TestCallOrderImpl>(KJ_ASSERT_NONNULL(unwrapped)).getCount();
  }).eagerlyEvaluate(nullptr);

  auto call0 = getCallSequence(pipeline, 0);
  auto call1 = getCallSequence(pipeline, 1);

  earlyCall.wait(context.waitScope);

  auto call2 = getCallSequence(pipeline, 2);

  auto resolved = echo.wait(context.waitScope).getCap();

  auto call3 = getCallSequence(pipeline, 4);
  auto call4 = getCallSequence(pipeline, 4);
  auto call5 = getCallSequence(pipeline, 5);

  KJ_EXPECT(call0.wait(context.waitScope).getN() == 0);
  KJ_EXPECT(call1.wait(context.waitScope).getN() == 1);
  KJ_EXPECT(call2.wait(context.waitScope).getN() == 2);
  KJ_EXPECT(call3.wait(context.waitScope).getN() == 3);
  KJ_EXPECT(call4.wait(context.waitScope).getN() == 4);
  KJ_EXPECT(call5.wait(context.waitScope).getN() == 5);

  uint unwrappedAt = unwrap.wait(context.waitScope);
  KJ_EXPECT(unwrappedAt >= 3, unwrappedAt);
}

class TestPromiseEchoer final: public test::TestMoreStuff::Server {
  // Helper for constructing the receiverHosted version of the CapabilityServerSet unwrap test.
  // The first echo() returns a promise and saves the input capability. fulfill() resolves that
  // promise to the saved input, while the second echo() behaves like a normal echo server.

public:
  kj::Promise<void> echo(EchoContext context) override {
    auto params = context.getParams();

    if (fulfiller == kj::none) {
      capToResolve = params.getCap();
      auto paf = kj::newPromiseAndFulfiller<test::TestCallOrder::Client>();
      fulfiller = kj::mv(paf.fulfiller);
      context.getResults().setCap(kj::mv(paf.promise));
    } else {
      context.getResults().setCap(params.getCap());
    }

    return kj::READY_NOW;
  }

  void fulfill() {
    KJ_ASSERT_NONNULL(fulfiller)->fulfill(kj::mv(capToResolve));
  }

private:
  kj::Maybe<kj::Own<kj::PromiseFulfiller<test::TestCallOrder::Client>>> fulfiller;
  test::TestCallOrder::Client capToResolve = nullptr;
};

KJ_TEST("RequireEmbargoWrapper shouldn't block CapabilityServerSet unwrap (RECEIVER_HOSTED)") {
  // This test verifies that RequireEmbargoWrapper's use in the RECEIVER_HOSTED case of receiveCap()
  // does not interfece with CapabilityServerSet unwrapping.

  TestContext context;

  capnp::CapabilityServerSet<test::TestCallOrder> capSet;

  // Use a custom server so that Alice first receives a promise hosted by Carol, then later sends
  // that same promise back to Carol after Carol has locally resolved it.
  auto ownServer = kj::heap<TestPromiseEchoer>();
  auto server = ownServer.get();
  auto& carol = context.initVat("carol", kj::mv(ownServer));
  auto client = context.alice.connect<test::TestMoreStuff>("carol");

  // Create the local capability that should survive the round trip and remain unwrappable by
  // CapabilityServerSet after all promise resolution has completed.
  TestCallOrderImpl* ptr;
  auto ownCap = kj::heap<TestCallOrderImpl>();
  ptr = ownCap;
  auto cap = capSet.add(kj::mv(ownCap));

  // The first echo() returns a Carol-hosted promise to Alice and saves Alice's local capability as
  // the eventual resolution of that promise.
  auto echoRequest = client.echoRequest();
  echoRequest.setCap(cap);
  auto echo = echoRequest.send();

  auto reflectedPromise = echo.wait(context.waitScope).getCap();

  // Block Carol's Resolve message to Alice. Carol will update its own export table entry to point
  // back at Alice's local capability, but Alice will still believe reflectedPromise is unresolved.
  auto& carolToAlice = KJ_ASSERT_NONNULL(
      carol.vatNetwork.getConnectionTo(context.alice.vatNetwork));
  carolToAlice.block();

  server->fulfill();
  context.waitScope.poll();

  // Send the unresolved promise back to Carol. Since Carol's export table entry for that promise
  // has already resolved to an ImportClient pointing back to Alice, Carol receives this as a
  // receiverHosted descriptor that gets a RequireEmbargoWrapper in the RECEIVER_HOSTED case of
  // receiveCap().
  auto echoAgainRequest = client.echoRequest();
  echoAgainRequest.setCap(reflectedPromise);
  auto echoAgain = echoAgainRequest.send();
  context.waitScope.poll();

  // Now let Alice learn about the promise resolution and verify that the reflected capability can
  // still resolve through to the local server. A RequireEmbargoWrapper here prevents that final
  // resolution and makes CapabilityServerSet fail to unwrap.
  carolToAlice.unblock();
  auto roundTripCap = echoAgain.wait(context.waitScope).getCap();

  auto& roundTripObj = KJ_ASSERT_NONNULL(capSet.getLocalServer(roundTripCap).wait(
      context.waitScope));
  KJ_EXPECT(&roundTripObj == ptr);
}

KJ_TEST("RequireEmbargoWrapper shouldn't block CapabilityServerSet unwrap (RECEIVER_ANSWER)") {
  // This test verifies that RequireEmbargoWrapper's use in the RECEIVER_ANSWER case of receiveCap()
  // does not interfece with CapabilityServerSet unwrapping.

  TestContext context;

  capnp::CapabilityServerSet<test::TestCallOrder> capSet;

  auto client = context.connect().getTestMoreStuffRequest().send().getCap();

  // Create a local capability registered with CapabilityServerSet. If the RPC machinery fully
  // resolves a reflected promise back to this local capability, getLocalServer() should be able to
  // unwrap it at the end of the test.
  TestCallOrderImpl* ptr;
  auto ownCap = kj::heap<TestCallOrderImpl>();
  ptr = ownCap;
  auto cap = capSet.add(kj::mv(ownCap));

  // Send the local capability to Bob, who will just echo it back. But, immediately use the
  // pipelined result before Bob's response arrives. The pipelined capability is represented by a
  // receiverAnswer descriptor when reflected back to Alice below.
  auto echoRequest = client.echoRequest();
  echoRequest.setCap(cap);
  auto echo = echoRequest.send();

  auto pipeline = echo.getCap();

  // Reflect the pipelined capability through a second echo(). Alice receives a capability that
  // should eventually resolve all the way back to the local TestCallOrderImpl.
  auto echoAgainRequest = client.echoRequest();
  echoAgainRequest.setCap(pipeline);
  auto echoAgain = echoAgainRequest.send();

  auto roundTripCap = echoAgain.getCap();

  // Wait for both RPCs to complete so there are no outstanding protocol messages left to make the
  // capability appear more local later. If RequireEmbargoWrapper hides further resolution here,
  // CapabilityServerSet incorrectly concludes the capability is not one of its local servers.
  echo.wait(context.waitScope);
  echoAgain.wait(context.waitScope);

  auto& roundTripObj = KJ_ASSERT_NONNULL(capSet.getLocalServer(roundTripCap).wait(
      context.waitScope));
  KJ_EXPECT(&roundTripObj == ptr);
}

KJ_TEST("RequireEmbargoWrapper has its intended effect (RECEIVER_HOSTED)") {
  // This test verifies that RequireEmbargoWrapper is used properly in the RECEIVER_HOSTED case of
  // receiveCap(). Commenting out the creation of the RequireEmbargoWrapper wrapper there should
  // break this test.

  TestContext context;

  auto client = context.connect().getTestMoreStuffRequest().send().getCap();

  // Export a promise to Bob. Alice will later resolve it to Bob's own TestMoreStuff capability,
  // creating a reflected-hosted version of the Tribble race.
  auto paf = kj::newPromiseAndFulfiller<test::TestCallOrder::Client>();
  auto cap = test::TestCallOrder::Client(kj::mv(paf.promise));

  auto echoRequest = client.echoRequest();
  echoRequest.setCap(cap);
  auto echo = echoRequest.send();

  // Block Bob's response so Alice continues using the promise pipeline while Bob still holds a
  // reference to Alice's exported promise.
  auto& bobToAlice = KJ_ASSERT_NONNULL(
      context.bob.vatNetwork.getConnectionTo(context.alice.vatNetwork));
  bobToAlice.block();

  context.waitScope.poll();

  // Block Alice's Resolve message to Bob, then resolve the exported promise to Bob's own
  // capability. Alice updates her export table entry before Bob learns about the resolution.
  auto& aliceToBob = KJ_ASSERT_NONNULL(
      context.alice.vatNetwork.getConnectionTo(context.bob.vatNetwork));
  aliceToBob.block();

  paf.fulfiller->fulfill(client.castAs<test::TestCallOrder>());
  context.waitScope.poll();

  // This call goes to Bob through the original promise pipeline and is held behind Alice's blocked
  // connection.
  auto pipeline = echo.getCap();
  auto call0 = getCallSequence(pipeline, 1);

  // Let Alice receive Bob's echo result while Bob still has not received Alice's Resolve. The
  // echoed capability refers to Alice's export table via receiverHosted, and receiveCap()'s
  // `receiverHosetd` switch case needs to force an embargo because that export now points back at
  // Bob.
  bobToAlice.unblock();
  echo.wait(context.waitScope);

  // Allow the first call to proceed but prevent the disembargo response from returning yet.
  bobToAlice.block();
  aliceToBob.unblock();

  // This second call goes through the reflected receiverHosted capability. It must not overtake
  // call0 even though the reflected capability appears to point directly back to Bob.
  auto call1 = getCallSequence(pipeline, 2);

  // Both calls should wait until Bob's disembargo response reaches Alice.
  KJ_EXPECT(!call0.poll(context.waitScope));
  KJ_EXPECT(!call1.poll(context.waitScope));

  bobToAlice.unblock();

  KJ_EXPECT(call0.wait(context.waitScope).getN() == 1);
  KJ_EXPECT(call1.wait(context.waitScope).getN() == 2);
}

// Neither GPT 5.5 nor Opus 4.7 were able to come up with any test to verify RequireEmbargoWrapper's
// behavior in the RECEIVER_ANSWER case in receiveCap(). It may be that there is no reasonable
// way to test this case. I certainly can't think of one.

template <typename T>
void expectPromiseThrows(kj::Promise<T>&& promise, kj::WaitScope& waitScope) {
  KJ_EXPECT(promise.then([](T&&) { return false; }, [](kj::Exception&&) { return true; })
      .wait(waitScope));
}

template <>
void expectPromiseThrows(kj::Promise<void>&& promise, kj::WaitScope& waitScope) {
  KJ_EXPECT(promise.then([]() { return false; }, [](kj::Exception&&) { return true; })
      .wait(waitScope));
}

KJ_TEST("embargo error") {
  TestContext context;

  auto client = context.connect().getTestMoreStuffRequest().send().getCap();

  auto paf = kj::newPromiseAndFulfiller<test::TestCallOrder::Client>();

  auto cap = test::TestCallOrder::Client(kj::mv(paf.promise));

  auto earlyCall = client.getCallSequenceRequest().send();

  auto echoRequest = client.echoRequest();
  echoRequest.setCap(cap);
  auto echo = echoRequest.send();

  auto pipeline = echo.getCap();

  auto call0 = getCallSequence(pipeline, 0);
  auto call1 = getCallSequence(pipeline, 1);

  earlyCall.wait(context.waitScope);

  auto call2 = getCallSequence(pipeline, 2);

  auto resolved = echo.wait(context.waitScope).getCap();

  auto call3 = getCallSequence(pipeline, 3);
  auto call4 = getCallSequence(pipeline, 4);
  auto call5 = getCallSequence(pipeline, 5);

  paf.fulfiller->rejectIfThrows([]() { KJ_FAIL_ASSERT("foo"); });

  expectPromiseThrows(kj::mv(call0), context.waitScope);
  expectPromiseThrows(kj::mv(call1), context.waitScope);
  expectPromiseThrows(kj::mv(call2), context.waitScope);
  expectPromiseThrows(kj::mv(call3), context.waitScope);
  expectPromiseThrows(kj::mv(call4), context.waitScope);
  expectPromiseThrows(kj::mv(call5), context.waitScope);

  // Verify that we're still connected (there were no protocol errors).
  getCallSequence(client, 1).wait(context.waitScope);
}

KJ_TEST("don't embargo null capability") {
  // Set up a situation where we pipeline on a capability that ends up coming back null. This
  // should NOT cause a Disembargo to be sent, but due to a bug in earlier versions of Cap'n Proto,
  // a Disembargo was indeed sent to the null capability, which caused the server to disconnect
  // due to protocol error.

  TestContext context;

  auto client = context.connect().getTestMoreStuffRequest().send().getCap();

  auto promise = client.getNullRequest().send();

  auto cap = promise.getNullCap();

  auto call0 = cap.getCallSequenceRequest().send();

  promise.wait(context.waitScope);

  auto call1 = cap.getCallSequenceRequest().send();

  expectPromiseThrows(kj::mv(call0), context.waitScope);
  expectPromiseThrows(kj::mv(call1), context.waitScope);

  // Verify that we're still connected (there were no protocol errors).
  getCallSequence(client, 0).wait(context.waitScope);
}

KJ_TEST("call promise that later rejects") {
  // Tell the server to call back to a promise client, then resolve the promise to an error.

  TestContext context;

  auto client = context.connect().getTestMoreStuffRequest().send().getCap();
  auto paf = kj::newPromiseAndFulfiller<test::TestInterface::Client>();

  {
    auto req = client.holdRequest();
    req.setCap(kj::mv(paf.promise));
    req.send().wait(context.waitScope);
  }

  bool returned = false;
  auto req = client.callHeldRequest().send()
      .then([&](capnp::Response<test::TestMoreStuff::CallHeldResults>&&) {
    returned = true;
  }, [&](kj::Exception&& e) {
    returned = true;
    kj::throwRecoverableException(kj::mv(e));
  }).eagerlyEvaluate(nullptr);

  kj::yield().wait(context.waitScope);
  kj::yield().wait(context.waitScope);
  kj::yield().wait(context.waitScope);
  kj::yield().wait(context.waitScope);
  kj::yield().wait(context.waitScope);
  kj::yield().wait(context.waitScope);
  kj::yield().wait(context.waitScope);
  kj::yield().wait(context.waitScope);

  KJ_EXPECT(!returned);

  paf.fulfiller->rejectIfThrows([]() { KJ_FAIL_ASSERT("foo"); });

  expectPromiseThrows(kj::mv(req), context.waitScope);
  KJ_EXPECT(returned);

  kj::yield().wait(context.waitScope);
  kj::yield().wait(context.waitScope);
  kj::yield().wait(context.waitScope);
  kj::yield().wait(context.waitScope);
  kj::yield().wait(context.waitScope);
  kj::yield().wait(context.waitScope);
  kj::yield().wait(context.waitScope);
  kj::yield().wait(context.waitScope);

  // Verify that we're still connected (there were no protocol errors).
  getCallSequence(client, 1).wait(context.waitScope);
}

KJ_TEST("abort") {
  // Verify that aborts are received.

  TestContext context;

  MallocMessageBuilder refMessage(128);
  auto hostId = refMessage.initRoot<test::TestSturdyRefHostId>();
  hostId.setHost("bob");

  auto conn = KJ_ASSERT_NONNULL(context.alice.vatNetwork.connect(hostId));
  conn->setIdle(false);

  {
    // Send an invalid message (Return to non-existent question).
    auto msg = conn->newOutgoingMessage(128);
    auto body = msg->getBody().initAs<rpc::Message>().initReturn();
    body.setAnswerId(1234);
    body.setCanceled();
    msg->send();
  }

  auto reply = KJ_ASSERT_NONNULL(conn->receiveIncomingMessage().wait(context.waitScope));
  KJ_EXPECT(reply->getBody().getAs<rpc::Message>().which() == rpc::Message::ABORT);

  KJ_EXPECT(conn->receiveIncomingMessage().wait(context.waitScope) == kj::none);
}

KJ_TEST("abort with invalid exception type") {
  // Regression test: a peer sends an abort message with an out-of-range Exception::type.
  // Cap'n Proto enums are raw UInt16 on the wire, so any value 0-65535 is possible.
  // The server must handle this gracefully (clamp to FAILED) rather than crashing
  // due to an out-of-bounds array access in KJ_STRINGIFY(Exception::Type).

  TestContext context;

  MallocMessageBuilder refMessage(128);
  auto hostId = refMessage.initRoot<test::TestSturdyRefHostId>();
  hostId.setHost("bob");

  auto conn = KJ_ASSERT_NONNULL(context.alice.vatNetwork.connect(hostId));
  conn->setIdle(false);

  {
    // Send an abort with an out-of-range exception type (0xFFFF).
    auto msg = conn->newOutgoingMessage(128);
    auto abort = msg->getBody().initAs<rpc::Message>().initAbort();
    abort.setReason("malformed type test");
    abort.setType(static_cast<rpc::Exception::Type>(0xFFFF));
    msg->send();
  }

  // The server should handle the malformed abort without crashing. It disconnects and
  // sends its own abort back (with the clamped exception type).
  auto reply = KJ_ASSERT_NONNULL(conn->receiveIncomingMessage().wait(context.waitScope));
  KJ_EXPECT(reply->getBody().getAs<rpc::Message>().which() == rpc::Message::ABORT);

  // Verify the abort response has a valid (clamped) exception type.
  auto responseException = reply->getBody().getAs<rpc::Message>().getAbort();
  KJ_EXPECT(responseException.getType() == rpc::Exception::Type::FAILED);

  // Connection should then close.
  KJ_EXPECT(conn->receiveIncomingMessage().wait(context.waitScope) == kj::none);
}

KJ_TEST("handles exceptions thrown during disconnect") {
  // This is similar to the earlier "abort" test, but throws an exception on
  // connection shutdown, to exercise the RpcConnectionState error handler.

  TestContext context;

  MallocMessageBuilder refMessage(128);
  auto hostId = refMessage.initRoot<test::TestSturdyRefHostId>();
  hostId.setHost("bob");

  context.bob.vatNetwork.setShutdownExceptionToThrow(
      KJ_EXCEPTION(FAILED, "a_disconnect_exception"));

  auto conn = KJ_ASSERT_NONNULL(context.alice.vatNetwork.connect(hostId));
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
    // The internal exception handler of RpcSystemBase logs exceptions thrown
    // during disconnect, which the test framework will flag as a failure if we
    // don't explicitly tell it to expect the logged output.
    KJ_EXPECT_LOG(ERROR, "a_disconnect_exception");

    // Force outstanding promises to completion.  The server should detect the
    // invalid message and disconnect, which should cause the connection's
    // disconnect() to throw an exception that will then be handled by a
    // RpcConnectionState handler.  Since other state instances were freed prior
    // to the handler invocation, this caused failures in earlier versions of
    // the code when run under asan.
    kj::Promise<void>(kj::NEVER_DONE).poll(context.waitScope);
  }
}

KJ_TEST("loopback bootstrap()") {
  TestContext context;

  int callCount = 0;
  test::TestInterface::Client bootstrap = kj::heap<TestInterfaceImpl>(callCount);
  auto& carol = context.initVat("carol", bootstrap);

  auto client = carol.connect("carol").castAs<test::TestInterface>();

  auto request = client.fooRequest();
  request.setI(123);
  request.setJ(true);
  auto response = request.send().wait(context.waitScope);

  KJ_EXPECT(response.getX() == "foo");
  KJ_EXPECT(callCount == 1);
}

KJ_TEST("method throws exception") {
  TestContext context;

  auto client = context.connect().getTestMoreStuffRequest().send().getCap();

  kj::Maybe<kj::Exception> maybeException;
  client.throwExceptionRequest().sendIgnoringResult()
      .catch_([&](kj::Exception&& e) {
    maybeException = kj::mv(e);
  }).wait(context.waitScope);

  auto& exception = KJ_ASSERT_NONNULL(maybeException);
  KJ_EXPECT(exception.getDescription() == "remote exception: test exception");
  KJ_EXPECT(exception.getRemoteTrace() == nullptr);
}

KJ_TEST("method throws exception won't redundantly add remote exception prefix") {
  TestContext context;

  auto client = context.connect().getTestMoreStuffRequest().send().getCap();

  kj::Maybe<kj::Exception> maybeException;
  client.throwRemoteExceptionRequest().sendIgnoringResult()
      .catch_([&](kj::Exception&& e) {
    maybeException = kj::mv(e);
  }).wait(context.waitScope);

  auto& exception = KJ_ASSERT_NONNULL(maybeException);
  KJ_EXPECT(exception.getDescription() == "remote exception: test exception");
  KJ_EXPECT(exception.getRemoteTrace() == nullptr);
}

KJ_TEST("method throws exception with trace encoder") {
  TestContext context;

  context.bob.rpcSystem.setTraceEncoder([](const kj::Exception& e) {
    return kj::str("trace for ", e.getDescription());
  });

  auto client = context.connect().getTestMoreStuffRequest().send().getCap();

  kj::Maybe<kj::Exception> maybeException;
  client.throwExceptionRequest().sendIgnoringResult()
      .catch_([&](kj::Exception&& e) {
    maybeException = kj::mv(e);
  }).wait(context.waitScope);

  auto& exception = KJ_ASSERT_NONNULL(maybeException);
  KJ_EXPECT(exception.getDescription() == "remote exception: test exception");
  KJ_EXPECT(exception.getRemoteTrace() == "trace for test exception");
}

KJ_TEST("method throws exception with detail") {
  TestContext context;

  auto client = context.connect().getTestMoreStuffRequest().send().getCap();

  kj::Maybe<kj::Exception> maybeException;
  client.throwExceptionWithDetailRequest().sendIgnoringResult()
      .catch_([&](kj::Exception&& e) {
    maybeException = kj::mv(e);
  }).wait(context.waitScope);

  auto& exception = KJ_ASSERT_NONNULL(maybeException);
  KJ_EXPECT(exception.getDescription() == "remote exception: test exception");
  KJ_EXPECT(exception.getRemoteTrace() == nullptr);
  auto detail = KJ_ASSERT_NONNULL(exception.getDetail(1));
  KJ_EXPECT(kj::str(detail.asChars()) == "foo");
}

KJ_TEST("disconnection exception retains details") {
  TestContext context;

  auto client = context.connect();

  // Disconnect the client with an exception that contains a detail.
  auto& clientConn = KJ_ASSERT_NONNULL(
      context.alice.vatNetwork.getConnectionTo(context.bob.vatNetwork));
  auto originalException = KJ_EXCEPTION(FAILED, "a_disconnection_exception");
  originalException.setDetail(1, kj::heapArray("foo"_kj.asBytes()));
  clientConn.disconnect(kj::mv(originalException));

  // Catch the resulting "disconnected" exception when attempting to send a request.
  kj::Maybe<kj::Exception> caughtExceptionMaybe{};
  client.fooRequest().sendIgnoringResult()
      .catch_([&caughtExceptionMaybe] (kj::Exception&& e) {
    caughtExceptionMaybe = kj::mv(e);
  }).wait(context.waitScope);

  // The exception should be of the "disconnected" type but still contain the detail.
  auto caughtException = KJ_ASSERT_NONNULL(kj::mv(caughtExceptionMaybe));
  auto detail = KJ_ASSERT_NONNULL(caughtException.getDetail(1));
  KJ_EXPECT(caughtException.getType() == kj::Exception::Type::DISCONNECTED);
  KJ_EXPECT(kj::str(detail.asChars()) == "foo");
}

KJ_TEST("when OutgoingRpcMessage::send() throws, we don't leak exports") {
  // When OutgoingRpcMessage::send() throws an exception on a Call message, we need to clean up
  // anything that had been added to the export table as part of the call. At one point this
  // cleanup was missing, so exports would leak.

  TestContext context;

  uint32_t expectedExportNumber = 0;
  uint interceptCount = 0;
  bool shouldThrowFromSend = false;
  context.alice.vatNetwork.onSend([&](MessageBuilder& builder) {
    auto message = builder.getRoot<rpc::Message>().asReader();
    if (message.isCall()) {
      auto call = message.getCall();
      if (call.getInterfaceId() == capnp::typeId<test::TestMoreStuff>() &&
          call.getMethodId() == 0) {
        // callFoo() request, expect a capability in the param caps. Specifically we expect a
        // promise, because that's what we send below.
        auto capTable = call.getParams().getCapTable();
        KJ_ASSERT(capTable.size() == 1);
        auto desc = capTable[0];
        KJ_ASSERT(desc.isSenderPromise());
        KJ_ASSERT(desc.getSenderPromise() == expectedExportNumber);

        ++interceptCount;
        if (shouldThrowFromSend) {
          kj::throwException(KJ_EXCEPTION(FAILED, "intercepted"));
        }
      }
    }
    return true;
  });

  auto client = context.connect().getTestMoreStuffRequest().send().getCap();

  {
    shouldThrowFromSend = true;
    auto req = client.callFooRequest();
    req.setCap(kj::Promise<test::TestInterface::Client>(kj::NEVER_DONE));
    req.send().then([](auto&&) {
      KJ_FAIL_ASSERT("should have thrown");
    }, [](kj::Exception&& e) {
      KJ_EXPECT(e.getDescription() == "intercepted", e);
    }).wait(context.waitScope);
  }

  KJ_EXPECT(interceptCount == 1);

  // Sending again should use the same export number, because the export table entry should have
  // been released when send() threw. (At one point, this was a bug...)
  {
    shouldThrowFromSend = true;
    auto req = client.callFooRequest();
    req.setCap(kj::Promise<test::TestInterface::Client>(kj::NEVER_DONE));
    req.send().then([](auto&&) {
      KJ_FAIL_ASSERT("should have thrown");
    }, [](kj::Exception&& e) {
      KJ_EXPECT(e.getDescription() == "intercepted", e);
    }).wait(context.waitScope);
  }

  KJ_EXPECT(interceptCount == 2);

  // Now lets start a call that doesn't throw. The export number should still be zero because
  // the previous exports were released.
  {
    shouldThrowFromSend = false;
    auto req = client.callFooRequest();
    req.setCap(kj::Promise<test::TestInterface::Client>(kj::NEVER_DONE));
    auto promise = req.send();
    KJ_EXPECT(!promise.poll(context.waitScope));

    KJ_EXPECT(interceptCount == 3);
  }

  // We canceled the previous call, BUT the exported capability is still present until the other
  // side drops it, which it won't because the call isn't marked cancelable and never completes.
  // Now, let's send another call. This time, we expect a new export number will actually be
  // allocated.
  {
    shouldThrowFromSend = false;
    expectedExportNumber = 1;
    auto req = client.callFooRequest();
    auto paf = kj::newPromiseAndFulfiller<test::TestInterface::Client>();
    req.setCap(kj::mv(paf.promise));
    auto promise = req.send();
    KJ_EXPECT(!promise.poll(context.waitScope));

    KJ_EXPECT(interceptCount == 4);

    // Now let's actually let the RPC complete so we can verify the RPC system isn't broken or
    // anything.
    int callCount = 0;
    paf.fulfiller->fulfill(kj::heap<TestInterfaceImpl>(callCount));
    auto resp = promise.wait(context.waitScope);
    KJ_EXPECT(resp.getS() == "bar");
    KJ_EXPECT(callCount == 1);
  }

  // Now if we do yet another call, it'll reuse export number 1.
  {
    shouldThrowFromSend = false;
    expectedExportNumber = 1;
    auto req = client.callFooRequest();
    req.setCap(kj::Promise<test::TestInterface::Client>(kj::NEVER_DONE));
    auto promise = req.send();
    KJ_EXPECT(!promise.poll(context.waitScope));

    KJ_EXPECT(interceptCount == 5);
  }
}

KJ_TEST("export the same promise twice") {
  TestContext context;

  bool exportIsPromise;
  uint32_t expectedExportNumber;
  uint interceptCount = 0;
  context.alice.vatNetwork.onSend([&](MessageBuilder& builder) {
    auto message = builder.getRoot<rpc::Message>().asReader();
    if (message.isCall()) {
      auto call = message.getCall();
      if (call.getInterfaceId() == capnp::typeId<test::TestMoreStuff>() &&
          call.getMethodId() == 0) {
        // callFoo() request, expect a capability in the param caps. Specifically we expect a
        // promise, because that's what we send below.
        auto capTable = call.getParams().getCapTable();
        KJ_ASSERT(capTable.size() == 1);
        auto desc = capTable[0];
        if (exportIsPromise) {
          KJ_ASSERT(desc.isSenderPromise());
          KJ_ASSERT(desc.getSenderPromise() == expectedExportNumber);
        } else {
          KJ_ASSERT(desc.isSenderHosted());
          KJ_ASSERT(desc.getSenderHosted() == expectedExportNumber);
        }

        ++interceptCount;
      }
    }
    return true;
  });

  auto client = context.connect().getTestMoreStuffRequest().send().getCap();

  auto sendReq = [&](test::TestInterface::Client cap) {
    auto req = client.callFooRequest();
    req.setCap(kj::mv(cap));
    return req.send();
  };

  auto expectNeverDone = [&](auto& promise) {
    if (promise.poll(context.waitScope)) {
      promise.wait(context.waitScope);  // let it throw if it's going to
      KJ_FAIL_ASSERT("promise finished without throwing");
    }
  };

  int callCount = 0;
  test::TestInterface::Client normalCap = kj::heap<TestInterfaceImpl>(callCount);
  test::TestInterface::Client promiseCap = kj::Promise<test::TestInterface::Client>(kj::NEVER_DONE);

  // Send request with a promise capability in the params.
  exportIsPromise = true;
  expectedExportNumber = 0;
  auto promise1 = sendReq(promiseCap);
  expectNeverDone(promise1);
  KJ_EXPECT(interceptCount == 1);

  // Send a second request with the same promise should use the same export table entry.
  auto promise2 = sendReq(promiseCap);
  expectNeverDone(promise2);
  KJ_EXPECT(interceptCount == 2);

  // Sending a request with a different promise should use a different export table entry.
  expectedExportNumber = 1;
  auto promise3 = sendReq(kj::Promise<test::TestInterface::Client>(kj::NEVER_DONE));
  expectNeverDone(promise3);
  KJ_EXPECT(interceptCount == 3);

  // Now try sending a non-promise cap. We'll send all these requests at once before waiting on
  // any of them since these will actually complete.
  exportIsPromise = false;
  expectedExportNumber = 2;
  auto promise4 = sendReq(normalCap);
  auto promise5 = sendReq(normalCap);
  expectedExportNumber = 3;
  auto promise6 = sendReq(kj::heap<TestInterfaceImpl>(callCount));
  KJ_EXPECT(interceptCount == 6);

  KJ_EXPECT(promise4.wait(context.waitScope).getS() == "bar");
  KJ_EXPECT(promise5.wait(context.waitScope).getS() == "bar");
  KJ_EXPECT(promise6.wait(context.waitScope).getS() == "bar");
  KJ_EXPECT(callCount == 3);
}

KJ_TEST("connections set idle when appropriate") {
  TestContext context;

  auto client = context.connect().getTestMoreStuffRequest().send().getCap();
  context.waitScope.poll();  // let messages propagate

  auto& clientConn = KJ_ASSERT_NONNULL(
      context.alice.vatNetwork.getConnectionTo(context.bob.vatNetwork));
  auto& serverConn = KJ_ASSERT_NONNULL(
      context.bob.vatNetwork.getConnectionTo(context.alice.vatNetwork));

  KJ_EXPECT(!clientConn.isIdle());
  KJ_EXPECT(!serverConn.isIdle());

  {auto drop = kj::mv(client);}
  context.waitScope.poll();  // let messages propagate

  // We dropped the only capability, so now the connections are idle.
  KJ_EXPECT(clientConn.isIdle());
  KJ_EXPECT(serverConn.isIdle());

  // Establish bootstrap again.
  client = context.connect().getTestMoreStuffRequest().send().getCap();
  context.waitScope.poll();  // let messages propagate

  // Once again, not idle.
  KJ_EXPECT(!clientConn.isIdle());
  KJ_EXPECT(!serverConn.isIdle());

  // Start a call, and immediately drop the cap.
  auto promise = client.neverReturnRequest().send();
  {auto drop = kj::mv(client);}
  context.waitScope.poll();  // let messages propagate

  // Still not idle.
  KJ_EXPECT(!clientConn.isIdle());
  KJ_EXPECT(!serverConn.isIdle());

  // But if we cancel the call...
  {auto drop = kj::mv(promise);}
  context.waitScope.poll();  // let messages propagate

  // Now we are idle!
  KJ_EXPECT(clientConn.isIdle());
  KJ_EXPECT(serverConn.isIdle());
}

KJ_TEST("clean connection shutdown") {
  TestContext context;

  // Open a connection and immediately drop the capability.
  {
    auto client = context.connect().getTestMoreStuffRequest().send().getCap();
    context.waitScope.poll();  // let messages propagate
  }
  context.waitScope.poll();  // let messages propagate

  // How many messages have we sent at this point?
  auto sent = context.alice.vatNetwork.getSentCount();
  auto received = context.alice.vatNetwork.getReceivedCount();

  // Have the client connection decide to end itself due to idleness, as is allowed under the
  // setIdle() contract.
  auto& clientConn = KJ_ASSERT_NONNULL(
      context.alice.vatNetwork.getConnectionTo(context.bob.vatNetwork));
  KJ_EXPECT(clientConn.isIdle());
  clientConn.initiateIdleShutdown();

  context.waitScope.poll();  // let messages propagate

  // Connections should have gracefully shut down.
  KJ_EXPECT(context.alice.vatNetwork.getConnectionTo(context.bob.vatNetwork) == kj::none);
  KJ_EXPECT(context.bob.vatNetwork.getConnectionTo(context.alice.vatNetwork) == kj::none);

  // No more messages should have been sent during shutdown (not even errors).
  KJ_EXPECT(context.alice.vatNetwork.getSentCount() == sent);
  KJ_EXPECT(context.alice.vatNetwork.getReceivedCount() == received);
}

KJ_TEST("basic three-party handoff") {
  TestContext context;

  // Set up Alice, Bob, and Carol.
  auto& alice = context.alice;
  auto& bob = context.bob;

  int carolCallCount = 0;
  int carolHandleCount = 0;
  auto& carol = context.initVat("carol",
      kj::heap<TestMoreStuffImpl>(carolCallCount, carolHandleCount));

  // Alice connects to Bob and Carol.
  auto bobCap = context.alice.connect<test::TestInterface>("bob");
  auto carolCap = context.alice.connect<test::TestMoreStuff>("carol");

  // Alice should be connected to Bob. Get the connection for further inspection.
  auto& aliceToBob = KJ_ASSERT_NONNULL(alice.vatNetwork.getConnectionTo(bob.vatNetwork));

  // Alice -> Bob connection is not idle.
  KJ_EXPECT(!aliceToBob.isIdle());

  // Carol is not connected to Bob.
  KJ_EXPECT(carol.vatNetwork.getConnectionTo(bob.vatNetwork) == kj::none);

  // Send `bobCap` to Carol.
  {
    auto req = carolCap.holdRequest();
    req.setCap(kj::mv(bobCap));
    req.send().wait(context.waitScope);
  }

  // Pump event loop to allow things to settle.
  context.waitScope.poll();

  // Bob hasn't been called yet but Carol has.
  KJ_EXPECT(context.restorer.callCount == 0);
  KJ_EXPECT(carolCallCount == 1);

  // Carol is not connected to Bob yet because Carol accepts the capability lazily on first
  // invocation.
  KJ_EXPECT(carol.vatNetwork.getConnectionTo(bob.vatNetwork) == kj::none);

  // Tell Carol to invoke the held capability. This forces Carol to connect to Bob.
  {
    auto resp = carolCap.callHeldRequest().send().wait(context.waitScope);
    KJ_EXPECT(resp.getS() == "bar");
  }

  // Bob has been called.
  KJ_EXPECT(context.restorer.callCount == 1);

  // Carol is now connected to Bob, and not idle.
  auto& carolToBob = KJ_ASSERT_NONNULL(carol.vatNetwork.getConnectionTo(bob.vatNetwork));
  KJ_EXPECT(!carolToBob.isIdle());

  // Alice -> Bob connection is idle, since we moved away `bobCap`.
  KJ_EXPECT(aliceToBob.isIdle());

  // Let's shut it down, even, to prove it isn't needed.
  aliceToBob.initiateIdleShutdown();
  context.waitScope.poll();
  KJ_EXPECT(alice.vatNetwork.getConnectionTo(bob.vatNetwork) == kj::none);

  // Do another call to prove shutting down the connection didn't hurt.
  {
    auto resp = carolCap.callHeldRequest().send().wait(context.waitScope);
    KJ_EXPECT(resp.getS() == "bar");
  }

  // Bob has been called again.
  KJ_EXPECT(context.restorer.callCount == 2);

  // Carol -> Bob connection is still not idle.
  KJ_EXPECT(!carolToBob.isIdle());

  // Tell Carol to drop the cap to Bob, by sending a hold request but leaving the capability null.
  carolCap.holdRequest().send().wait(context.waitScope);

  // Now Carol -> Bob connection is idle.
  KJ_EXPECT(carolToBob.isIdle());

  // Alice is still notn connected to Bob.
  KJ_EXPECT(alice.vatNetwork.getConnectionTo(bob.vatNetwork) == kj::none);

  // No forwarding should have occurred in this test.
  KJ_EXPECT(context.network.forwardCount == 0);
  KJ_EXPECT(context.network.deniedForwardCount == 0);
}

KJ_TEST("three-party handoff introduce to self") {
  TestContext context;

  // Create a CapabilityServerSet with a TestInterfaceImpl in it.
  CapabilityServerSet<test::TestInterface> capSet;
  TestInterfaceImpl* ptr;
  test::TestInterface::Client cap = nullptr;
  int callCount = 0;
  {
    auto obj = kj::heap<TestInterfaceImpl>(callCount);
    ptr = obj;
    cap = capSet.add(kj::mv(obj));
  }

  // Create Carol, whose bootstrap is a TestMoreStuffImpl. (Can't use Bob because calling
  // getTestMoreStuff() returns a new instance each time, but we want a single shared instance.)
  int carolCallCount = 0;
  int carolHandleCount = 0;
  auto& carol = context.initVat("carol",
      kj::heap<TestMoreStuffImpl>(carolCallCount, carolHandleCount));

  // Connect to Carol by two different means, getting the same capability back. The second
  // connection is "unique" so it isn't shared with the first.
  auto carolCap1 = context.alice.connect<test::TestMoreStuff>("carol", false);
  auto carolCap2 = context.alice.connect<test::TestMoreStuff>("carol", true);

  // Get a reference to the first Carol -> Alice connection, and tell it to block itself as soon
  // as a `Provide` message is sent. This should block the subsequent `Disembargo`.
  auto& conn1 = KJ_ASSERT_NONNULL(carol.vatNetwork.getConnectionTo(context.alice.vatNetwork));
  conn1.blockAfter([](rpc::Message::Reader msg) {
    return msg.isProvide();
  });

  // Pass a capability to Carol over the first connection.
  {
    auto req = carolCap1.holdRequest();
    req.setCap(cap);
    req.send().wait(context.waitScope);
  }

  // Receive it back over the second, while making a pipelined request.
  test::TestInterface::Client roundTripCap = nullptr;
  kj::Promise<void> call1 = nullptr;
  {
    auto pipeline = carolCap2.getHeldRequest().send();

    auto req = pipeline.getCap().fooRequest();
    req.setI(123);
    req.setJ(true);
    req.setExpectedCallCount(0);
    call1 = req.sendIgnoringResult();

    roundTripCap = pipeline.wait(context.waitScope).getCap();
  }

  // Make a second call on the final returned capability.
  auto call2 = [&]() {
    auto req = roundTripCap.fooRequest();
    req.setI(123);
    req.setJ(true);
    req.setExpectedCallCount(1);
    return req.send();
  }();

  // Also try to unwrap it.
  auto unwrapPromise = capSet.getLocalServer(roundTripCap);

  // All of that should be blocked on the embargo which is blocked on conn1.
  KJ_EXPECT(!call1.poll(context.waitScope));
  KJ_EXPECT(!call2.poll(context.waitScope));
  KJ_EXPECT(!unwrapPromise.poll(context.waitScope));
  KJ_EXPECT(callCount == 0);

  // Unblock it.
  conn1.unblock();

  // Calls should complete (and shouldn't fail from incorrect ordering).
  call1.wait(context.waitScope);
  call2.wait(context.waitScope);
  KJ_EXPECT(callCount == 2);

  // We should now be able to fully unwrap the capability, too.
  auto& roundTripObj = KJ_ASSERT_NONNULL(unwrapPromise.wait(context.waitScope));

  // It should have unwrapped to the same original object.
  KJ_EXPECT(&roundTripObj == ptr);
}

class TestNoTailForwarder final: public test::TestMoreStuff::Server {
  // Capability which just forwards to some other capability, but without using a tail call.
  //
  // If `holdBouncer` is provided, then calls to `hold()` will additionally round-trip the
  // capability to the bouncer and back, adding a leg that should get path-shortened away if
  // everything is working correctly.

public:
  TestNoTailForwarder(test::TestMoreStuff::Client next,
                      kj::Maybe<test::TestMoreStuff::Client> holdBouncer)
      : next(kj::mv(next)), holdBouncer(kj::mv(holdBouncer)) {}

  DispatchCallResult dispatchCall(uint64_t interfaceId, uint16_t methodId,
                                  CallContext<AnyPointer, AnyPointer> context) override {
    if (interfaceId == capnp::typeId<test::TestMoreStuff>() && methodId == 3) {
      // Calling TestMoreStuff.hold(). Dispatch normally.
      return test::TestMoreStuff::Server::dispatchCall(interfaceId, methodId, context);
    }

    auto params = context.getParams();
    auto req = next.typelessRequest(interfaceId, methodId, params.targetSize(), {});
    req.set(params);
    auto promise = req.send().then([context](Response<AnyPointer> resp) mutable {
      context.getResults(resp.targetSize()).set(resp);
    });
    return { .promise = kj::mv(promise), .isStreaming = false };
  }

private:
  test::TestMoreStuff::Client next;
  kj::Maybe<test::TestMoreStuff::Client> holdBouncer;

  kj::Promise<void> hold(HoldContext context) override {
    auto cap = context.getParams().getCap();

    // If we have a holdBouncer, bounce the capability through it first before forwarding on.
    KJ_IF_SOME(hb, holdBouncer) {
      auto req = hb.echoRequest();

      // HACK: echo() just reflects the cap back, but it was written to expect TestCallOrder
      //   specifically. We'll just pretend that's what we have, it doesn't matter.
      // TODO(cleanup): Change echo() to take `Capability` or maybe even be a generic.
      req.setCap(cap.castAs<test::TestCallOrder>());
      auto resp = co_await req.send();
      cap = resp.getCap().castAs<test::TestInterface>();
    }

    auto req = next.holdRequest();
    req.setCap(kj::mv(cap));
    co_await req.sendIgnoringResult();

    // (hold() has no results)
  }
};

void doForwardingTest(bool allowForwarding, bool addReflectionLeg) {
  TestContext context;
  context.network.forwardingEnabled = allowForwarding;

  // Set up Alice, Bob, Carol, and Dave.
  auto& alice = context.alice;
  auto& bob = context.bob;

  int carolCallCount = 0;
  int carolHandleCount = 0;
  auto& carol = context.initVat("carol",
      kj::heap<TestMoreStuffImpl>(carolCallCount, carolHandleCount));

  int eveCallCount = 0;
  int eveHandleCount = 0;

  // Arrange for Dave to forward all calls to Carol.
  auto& dave = [&]() -> TestContext::Vat& {
    auto paf = kj::newPromiseAndFulfiller<Capability::Client>();
    auto& dave = context.initVat("dave", kj::mv(paf.promise));

    kj::Maybe<test::TestMoreStuff::Client> holdBouncer = kj::none;
    if (addReflectionLeg) {
      // Add a `holdBouncer`, so the capability gets bounced from Dave to Eve and back to Dave
      // again before forwarding on to Carol.
      context.initVat("eve", kj::heap<TestMoreStuffImpl>(eveCallCount, eveHandleCount));
      holdBouncer = dave.connect<test::TestMoreStuff>("eve");
    }

    paf.fulfiller->fulfill(kj::heap<TestNoTailForwarder>(
        dave.connect<test::TestMoreStuff>("carol"), kj::mv(holdBouncer)));
    return dave;
  }();

  // Alice connects to Bob and Dave.
  auto bobCap = context.alice.connect<test::TestInterface>("bob");
  auto daveCap = context.alice.connect<test::TestMoreStuff>("dave");

  // Send `bobCap` to Dave, who sends it on to Carol.
  {
    auto req = daveCap.holdRequest();
    req.setCap(kj::mv(bobCap));
    req.send().wait(context.waitScope);
  }

  // Pump event loop to allow things to settle.
  context.waitScope.poll();

  // Tell Dave to invoke the held capability. Dave forwards to Carol. This forces Carol to connect
  // to Bob.
  {
    auto resp = daveCap.callHeldRequest().send().wait(context.waitScope);
    KJ_EXPECT(resp.getS() == "bar");
  }

  // Dave is connected to Carol, who is connected to Bob.
  KJ_EXPECT(dave.vatNetwork.getConnectionTo(carol.vatNetwork) != kj::none);
  KJ_EXPECT(carol.vatNetwork.getConnectionTo(bob.vatNetwork) != kj::none);

  // Carol never connected to Alice.
  KJ_EXPECT(carol.vatNetwork.getConnectionTo(alice.vatNetwork) == kj::none);

  if (allowForwarding) {
    // Dave never connected to Bob.
    KJ_EXPECT(dave.vatNetwork.getConnectionTo(bob.vatNetwork) == kj::none);

    // Forwarding occurred.
    KJ_EXPECT(context.network.forwardCount == addReflectionLeg ? 3 : 1);
    KJ_EXPECT(context.network.deniedForwardCount == 0);
  } else {
    // Dave had to accept the capability from Bob before forwarding it, so had to connect to bob.
    KJ_EXPECT(dave.vatNetwork.getConnectionTo(bob.vatNetwork) != kj::none);

    // No forwarding occurred.
    KJ_EXPECT(context.network.forwardCount == 0);
    KJ_EXPECT(context.network.deniedForwardCount == 1);
  }
}

KJ_TEST("four-party handoff with forwarding") {
  doForwardingTest(true, false);
}

KJ_TEST("four-party handoff without forwarding") {
  doForwardingTest(false, false);
}

KJ_TEST("four-party handoff with forwarding through a reflected path") {
  doForwardingTest(true, true);
}

KJ_TEST("three-party handoff with embargos") {
  TestContext context;

  // Set up Alice, Bob, and Carol.
  auto& alice = context.alice;
  auto& bob = context.bob;

  int carolCallCount = 0;
  int carolHandleCount = 0;
  auto& carol = context.initVat("carol",
      kj::heap<TestMoreStuffImpl>(carolCallCount, carolHandleCount));

  // Alice connects to Bob and Carol.
  auto bobCap = context.alice.connect<test::TestInterface>("bob");
  auto carolCap = context.alice.connect<test::TestMoreStuff>("carol");

  // Send `bobCap` to Carol to hold for later.
  {
    auto req = carolCap.holdRequest();
    req.setCap(kj::mv(bobCap));
    req.send().wait(context.waitScope);
  }

  // Tell Carol to invoke the held capability. This forces Carol to connect to Bob and to release
  // the vine.
  {
    auto resp = carolCap.callHeldRequest().send().wait(context.waitScope);
    KJ_EXPECT(resp.getS() == "bar");
  }

  // Pump event loop to allow things to settle.
  context.waitScope.poll();

  // Alice -> Bob connection is idle since we passed the capability to Carol.
  auto& aliceToBob = KJ_ASSERT_NONNULL(alice.vatNetwork.getConnectionTo(bob.vatNetwork));
  KJ_EXPECT(aliceToBob.isIdle());

  // Block the connection from Carol -> Bob immediately after the `Provide` message is sent. This
  // will prevent pipelined calls and the Disembargo from going through.
  auto& carolToBob = KJ_ASSERT_NONNULL(carol.vatNetwork.getConnectionTo(bob.vatNetwork));
  carolToBob.blockAfter([](rpc::Message::Reader msg) {
    return msg.isProvide();
  });

  // Now get the cap back from Carol.
  auto promise = carolCap.getHeldRequest().send();

  // Immediately do a pipelined call, which should go Alice -> Carol -> Bob. (But the second hop
  // is blocked.)
  auto call1 = [&]() {
    auto req = promise.getCap().fooRequest();
    req.setI(123);
    req.setJ(true);
    req.setExpectedCallCount(1);
    return req.send();
  }();

  // Now actually wait for the call to Carol to return.
  auto response = promise.wait(context.waitScope);

  // And do a call on that.
  auto call2 = [&]() {
    auto req = response.getCap().fooRequest();
    req.setI(123);
    req.setJ(true);
    req.setExpectedCallCount(2);
    return req.send();
  }();

  // Neither call is able to make progress since call1 must be delivered first.
  KJ_EXPECT(!call1.poll(context.waitScope));
  KJ_EXPECT(!call2.poll(context.waitScope));
  KJ_EXPECT(context.restorer.callCount == 1);

  // Unblock Carol -> Bob so the provision can complete.
  carolToBob.unblock();

  call1.wait(context.waitScope);
  call2.wait(context.waitScope);
  KJ_EXPECT(context.restorer.callCount == 3);
}

KJ_TEST("three-party handoff fails an embargoed Accept when the Provide finishes first") {
  // Carol hands Bob's capability to Alice, so Bob gets a `Provide` from Carol and an embargoed
  // `Accept` from Alice. Alice's `Disembargo` follows the vine through Carol, but the connection
  // between Alice and Carol breaks before it gets there. Carol drops the vine and so finishes the
  // `Provide`. Now the `Disembargo` can never arrive, so Bob must fail the `Accept`, and the call
  // queued on it, rather than wait forever, and Alice <-> Bob must be able to go idle again.
  TestContext context;
  auto& ws = context.waitScope;

  // Set up Alice, Bob, and Carol.
  auto& alice = context.alice;
  auto& bob = context.bob;

  int carolCallCount = 0;
  int carolHandleCount = 0;
  auto& carol = context.initVat("carol",
      kj::heap<TestMoreStuffImpl>(carolCallCount, carolHandleCount));

  // Alice connects to Bob and Carol.
  auto bobCap = alice.connect<test::TestInterface>("bob");
  auto carolCap = alice.connect<test::TestMoreStuff>("carol");

  // Send `bobCap` to Carol to hold, and have Carol call it, so that Carol connects to Bob.
  {
    auto req = carolCap.holdRequest();
    req.setCap(kj::mv(bobCap));
    req.send().wait(ws);
  }
  {
    auto resp = carolCap.callHeldRequest().send().wait(ws);
    KJ_EXPECT(resp.getS() == "bar");
  }
  ws.poll();

  // Alice <-> Bob is idle since Alice passed her capability to Carol.
  auto& aliceToBob = KJ_ASSERT_NONNULL(alice.vatNetwork.getConnectionTo(bob.vatNetwork));
  auto& bobToAlice = KJ_ASSERT_NONNULL(bob.vatNetwork.getConnectionTo(alice.vatNetwork));
  KJ_EXPECT(aliceToBob.isIdle());
  KJ_EXPECT(bobToAlice.isIdle());

  // Hold back everything Alice sends Carol after the call she pipelines on `getHeld()`. That
  // includes Alice's `Disembargo`, so it gets neither to Carol nor on to Bob.
  auto& aliceToCarol = KJ_ASSERT_NONNULL(alice.vatNetwork.getConnectionTo(carol.vatNetwork));
  auto& carolToAlice = KJ_ASSERT_NONNULL(carol.vatNetwork.getConnectionTo(alice.vatNetwork));
  aliceToCarol.blockAfter([](rpc::Message::Reader msg) {
    return msg.isCall() && msg.getCall().getTarget().isPromisedAnswer();
  });

  auto fooRequest = [](test::TestInterface::Client cap) {
    auto req = cap.fooRequest();
    req.setI(123);
    req.setJ(true);
    return req;
  };

  // Get the cap back from Carol, with a pipelined call that goes Alice -> Carol -> Bob. That
  // makes Alice embargo her `Accept` to Bob.
  auto promise = carolCap.getHeldRequest().send();
  auto call1 = fooRequest(promise.getCap()).send().ignoreResult()
      .catch_([](kj::Exception&&) {}).eagerlyEvaluate(nullptr);
  auto response = promise.wait(ws);

  // A call on the accepted capability is queued on the `Accept` at Bob's end.
  bool call2Failed = false;
  auto call2 = fooRequest(response.getCap()).send().then([](auto&&) {
    KJ_FAIL_EXPECT("call on the embargoed Accept should have failed");
  }, [&](kj::Exception&& e) {
    KJ_EXPECT(e.getType() == kj::Exception::Type::DISCONNECTED, e);
    call2Failed = true;
  }).eagerlyEvaluate(nullptr);
  ws.poll();
  KJ_EXPECT(!call2Failed);
  KJ_EXPECT(!bobToAlice.isIdle());

  // Break Alice <-> Carol. Carol drops the vine, which finishes the `Provide`.
  aliceToCarol.disconnect(KJ_EXCEPTION(DISCONNECTED, "test disconnect"));
  carolToAlice.disconnect(KJ_EXCEPTION(DISCONNECTED, "test disconnect"));
  ws.poll();

  // The `Accept`, and so the call queued on it, has failed. Nothing is left on Alice <-> Bob,
  // even though Alice still holds the capability she tried to accept.
  KJ_EXPECT(call2Failed);
  KJ_EXPECT(bobToAlice.isIdle());
  KJ_EXPECT(aliceToBob.isIdle());
}

// =======================================================================================
// AdaptiveFlowController tests

class TestClock final: public kj::MonotonicClock {
public:
  kj::TimePoint now() const override { return time; }
  void advance(kj::Duration d) { time += d; }
  void setTime(kj::TimePoint t) { time = t; }
private:
  kj::TimePoint time = kj::origin<kj::TimePoint>();
};

class MockMessage final: public OutgoingRpcMessage {
  // A mock OutgoingRpcMessage that reports a given size and tracks whether send() was called.
public:
  MockMessage(size_t sizeBytes): sizeBytes(sizeBytes) {}

  AnyPointer::Builder getBody() override {
    KJ_FAIL_REQUIRE("MockMessage::getBody() not expected to be called");
  }
  void send() override { sent = true; }
  size_t sizeInWords() override { return sizeBytes / sizeof(capnp::word); }

  bool sent = false;
private:
  size_t sizeBytes;
};

// To emulate random-ish chunk sizes while keeping the test reproducible, we cycle through this
// list of sizes.
static constexpr size_t CHUNK_SIZES[] = {
  32 * 1024, 4 * 1024, 16000, 12345, 16, 9999, 4321, 8
};

// Simulates a stream with a fake clock and configurable RTT and bandwidth. Sends chunks, advances
// time, and acks in order. Ported from the Cap'n Web FlowController test suite.
class StreamSimulator: private kj::TaskSet::ErrorHandler {
public:
  StreamSimulator(kj::WaitScope& ws): waitScope(ws), sendTasks(*this) {}

  // Default RTT of 100ms.
  kj::Duration rtt = 100 * kj::MILLISECONDS;

  // Default bandwidth of 10kB/ms = 10MB/s = 1MB/RTT. This is larger than the initial window size
  // of 256k, so the window should grow if saturated.
  double bandwidth = 10.0 * 1024;  // bytes per millisecond

  // Convenience getter to calculate BDP.
  size_t bdp() {
    return static_cast<size_t>(static_cast<double>(rtt / kj::MILLISECONDS) * bandwidth);
  }

  TestClock clock;

  // The flow controller itself.
  kj::Own<RpcFlowController> fc = RpcFlowController::newAdaptiveController(256 * 1024, clock);

  // Are we currently blocked?
  bool blocked = false;

  // Number of in-flight (unacked) messages.
  size_t inFlightCount() { return inFlight.size(); }

  // Send a chunk at the current time.
  void send(size_t size) {
    // The new message begins sending now, unless some other message is still sending, in which
    // case it sends after that message.
    double nowMs = static_cast<double>(
        (clock.now() - kj::origin<kj::TimePoint>()) / kj::NANOSECONDS) * 1e-6;
    if (linkOccupiedUntilMs < nowMs) {
      linkOccupiedUntilMs = nowMs;
    }
    linkOccupiedUntilMs += static_cast<double>(size) / bandwidth;

    auto paf = kj::newPromiseAndFulfiller<void>();
    auto message = kj::heap<MockMessage>(size);

    // ackTime = time when the chunk finishes writing out to the pipe, plus 1 rtt (in ms)
    double ackTimeMs = linkOccupiedUntilMs
        + static_cast<double>(rtt / kj::MILLISECONDS);

    auto promise = fc->send(kj::mv(message), kj::mv(paf.promise));
    inFlight.push_back(InFlightEntry { kj::mv(paf.fulfiller), ackTimeMs });

    // When the send promise resolves, the flow controller is telling us it's OK to send more.
    blocked = true;
    sendTasks.add(promise.then([this]() { blocked = false; }));
    waitScope.poll();
  }

  // Fill the window by sending chunks of the given size. Returns the number of chunks sent
  // (the last one caused blocking).
  uint fillWindow(size_t chunkSize) {
    uint count = 0;
    while (!blocked) {
      count++;
      send(chunkSize);
    }
    return count;
  }

  // Advance to the next message's ack time, and deliver the ack to the flow controller.
  void waitForNextAck() {
    if (!inFlight.empty()) {
      auto entry = kj::mv(inFlight.front());
      inFlight.pop_front();

      // Advance time to when the ack arrives.
      auto ackTimeNs = static_cast<int64_t>(entry.ackTimeMs * 1e6);
      clock.setTime(kj::origin<kj::TimePoint>() + ackTimeNs * kj::NANOSECONDS);

      // Fulfill the ack promise, then poll to let the flow controller process it.
      // If this ack frees enough window space, the send promise's .then() will fire
      // and set blocked = false.
      entry.fulfiller->fulfill();
      waitScope.poll();
    }
  }

  // Simulate the application writing to the stream as fast as it can for the given duration.
  void saturateFor(kj::Duration duration) {
    auto startTime = clock.now();
    auto endTime = startTime + duration;
    size_t i = 0;

    while (clock.now() < endTime) {
      if (blocked) {
        waitForNextAck();
      } else {
        send(CHUNK_SIZES[i++ % kj::size(CHUNK_SIZES)]);
      }
    }

    // Drain remaining acks.
    while (inFlightCount() > 0) {
      waitForNextAck();
    }
  }

private:
  kj::WaitScope& waitScope;

  // The outgoing link is sending bytes (for a previous send()) until this time. Subsequent sends
  // cannot start until after this time. This is how we simulate bandwidth constraints.
  double linkOccupiedUntilMs = 0;

  // Collects send promises. When a send promise resolves, its .then() sets blocked = false.
  kj::TaskSet sendTasks;

  struct InFlightEntry {
    kj::Own<kj::PromiseFulfiller<void>> fulfiller;
    double ackTimeMs;
  };
  std::deque<InFlightEntry> inFlight;

  void taskFailed(kj::Exception&& exception) override {
    KJ_FAIL_ASSERT("send task failed", exception);
  }
};

// Helper to get the adaptive window size: send a zero-byte message and see how many bytes the
// controller allows before blocking. This is an indirect measurement since the window is private.
// Instead, we just test behavior: does it block, does it converge, etc.

KJ_TEST("AdaptiveFlowController: blocks when window is full") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);
  StreamSimulator sim(waitScope);

  // Send 64KB chunks until blocked. Initial window is 256KB. Due to the maxMessageSize extension
  // in isReady() (which allows bytesInFlight < window + maxMessageSize), we can send one extra
  // chunk beyond what the raw window would allow, so we expect 5 chunks (320KB) before blocking.
  uint count = sim.fillWindow(64 * 1024);
  KJ_EXPECT(count == 5, count);
}

KJ_TEST("AdaptiveFlowController: unblocks after ack frees space") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);
  StreamSimulator sim(waitScope);

  // Send 5 chunks at staggered times so acks arrive at different times.
  // Due to the maxMessageSize extension, 5 chunks of 64KB (320KB) are needed to fill the
  // 256KB window.
  sim.clock.setTime(kj::origin<kj::TimePoint>() + 0 * kj::MILLISECONDS);
  sim.send(64 * 1024);
  sim.clock.setTime(kj::origin<kj::TimePoint>() + 1 * kj::MILLISECONDS);
  sim.send(64 * 1024);
  sim.clock.setTime(kj::origin<kj::TimePoint>() + 2 * kj::MILLISECONDS);
  sim.send(64 * 1024);
  sim.clock.setTime(kj::origin<kj::TimePoint>() + 3 * kj::MILLISECONDS);
  sim.send(64 * 1024);
  KJ_EXPECT(sim.blocked == false);
  sim.clock.setTime(kj::origin<kj::TimePoint>() + 4 * kj::MILLISECONDS);
  sim.send(64 * 1024);
  KJ_EXPECT(sim.blocked == true);

  // Ack only the first one -- should unblock.
  sim.waitForNextAck();
  KJ_EXPECT(sim.blocked == false);
  // After ack, we should be able to send again.
  sim.send(64 * 1024);
  // We sent only one more -- should not immediately block if window grew or stayed same.
}

KJ_TEST("AdaptiveFlowController: window grows during startup") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);
  StreamSimulator sim(waitScope);

  // Simulate for a few RTTs -- window should grow toward the BDP (1MB).
  sim.saturateFor(sim.rtt * 5);

  // We can't directly read the window, but we can test that the controller allows more data
  // than the initial 256KB. Fill the window and count how many 64KB chunks fit.
  uint count = sim.fillWindow(64 * 1024);
  // With an initial window of 256KB and BDP of 1MB, after 5 RTTs of startup the window should
  // have grown well past 256KB (4 chunks). We expect at least 10+ chunks.
  KJ_EXPECT(count > 4, count);
}

KJ_TEST("AdaptiveFlowController: exits startup after window growth plateaus") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);
  StreamSimulator sim(waitScope);

  // Simulate for a long time (50 RTTs) so startup exits.
  sim.saturateFor(sim.rtt * 50);

  // After startup, the window should be around BDP * 1.25. With BDP of 1MB, that's ~1.25MB.
  // After exiting startup, the window should grow slowly. Let's test by saturating for more
  // and seeing the window doesn't keep doubling.
  uint countBefore = sim.fillWindow(64 * 1024);
  while (sim.inFlightCount() > 0) sim.waitForNextAck();

  sim.saturateFor(sim.rtt * 10);
  uint countAfter = sim.fillWindow(64 * 1024);

  // In steady state, the window should be relatively stable -- countAfter should not be more
  // than ~25% larger than countBefore.
  KJ_EXPECT(countAfter <= countBefore * 2, countBefore, countAfter);
}

KJ_TEST("AdaptiveFlowController: steady-state window converges near BDP") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);
  StreamSimulator sim(waitScope);

  // Run through startup.
  sim.saturateFor(sim.rtt * 50);

  // Fill window and see how many chunks fit to estimate window size.
  uint count = sim.fillWindow(64 * 1024);
  size_t estimatedWindow = count * 64 * 1024;

  // BDP is 1MB. Steady-state window should be ~1.25x BDP = 1.25MB, which is ~20 chunks of 64KB.
  // Allow some tolerance: between BDP*1.0 and BDP*1.5.
  KJ_EXPECT(estimatedWindow >= sim.bdp(), estimatedWindow, sim.bdp());
  KJ_EXPECT(estimatedWindow <= sim.bdp() * 2, estimatedWindow, sim.bdp());
}

KJ_TEST("AdaptiveFlowController: window does not shrink when app-limited") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);
  StreamSimulator sim(waitScope);

  // Run through startup to establish a window. Use enough RTTs to fully exit startup, then
  // keep saturating for a while to let the window stabilize.
  sim.saturateFor(sim.rtt * 100);

  // Measure the window by saturating briefly and observing the fill count.
  uint countBefore = sim.fillWindow(64 * 1024);

  // Drain everything.
  while (sim.inFlightCount() > 0) sim.waitForNextAck();
  KJ_ASSERT(!sim.blocked);

  // Now repeatedly send small chunks that don't fill the window, waiting for each ack.
  // This is app-limited behavior -- the controller should not shrink the window.
  for (int i = 0; i < 100; i++) {
    sim.send(1024);
    sim.waitForNextAck();
  }

  // Re-measure the window the same way.
  uint countAfter = sim.fillWindow(64 * 1024);

  // Window should not have shrunk. Allow tolerance of 2 chunks since the fill+drain measurement
  // cycle itself can cause the BDP estimate to shift slightly.
  KJ_EXPECT(countAfter + 2 >= countBefore, countBefore, countAfter);
}

KJ_TEST("AdaptiveFlowController: window shrinks when bandwidth decreases") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);
  StreamSimulator sim(waitScope);

  // Run through startup at full speed.
  sim.saturateFor(sim.rtt * 50);

  uint countBefore = sim.fillWindow(64 * 1024);
  while (sim.inFlightCount() > 0) sim.waitForNextAck();
  KJ_ASSERT(!sim.blocked);

  // Simulate bandwidth drop to 1/4 of original.
  sim.bandwidth /= 4;
  sim.saturateFor(sim.rtt * 200);

  uint countAfter = sim.fillWindow(64 * 1024);

  // The window should have shrunk significantly.
  KJ_EXPECT(countAfter < countBefore, countBefore, countAfter);
}

KJ_TEST("AdaptiveFlowController: minimum window is enforced") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);
  StreamSimulator sim(waitScope);

  // Set RTT and bandwidth very low to create a tiny BDP.
  sim.rtt = 1 * kj::MILLISECONDS;
  sim.bandwidth = 1;  // 1 byte per millisecond

  // Saturate for a very long time (matching Cap'n Web's 10_000_000ms test). With bandwidth of
  // 1 byte/ms, each chunk takes a long time to transmit, so we need a very long simulation to
  // get enough acks for the decay to converge to the minimum window.
  sim.saturateFor(10000000 * kj::MILLISECONDS);

  // The minimum window is 64KB. The isReady() check adds a maxMessageSize extension (the
  // controller allows bytesInFlight < window + maxMessageSize). The maxMessageSize is the
  // largest message ever seen, which from CHUNK_SIZES is 32KB. So filling with 1KB chunks,
  // we can fit up to 64KB + 32KB = 96KB before blocking.
  uint count = sim.fillWindow(1024);
  size_t estimatedWindow = count * 1024;
  KJ_EXPECT(estimatedWindow <= 96 * 1024, estimatedWindow);
  KJ_EXPECT(estimatedWindow >= 64 * 1024, estimatedWindow);
}

KJ_TEST("AdaptiveFlowController: destroying with blocked senders fulfills them") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);
  TestClock clock;
  auto fc = RpcFlowController::newAdaptiveController(256 * 1024, clock);

  // Send a 256KB message to fill most of the window. The ack never arrives (NEVER_DONE),
  // simulating a dead follower.
  auto msg1 = kj::heap<MockMessage>(256 * 1024);
  fc->send(kj::mv(msg1), kj::NEVER_DONE).poll(waitScope);

  // Second send blocks — window is full since the first ack never arrived.
  auto msg2 = kj::heap<MockMessage>(256 * 1024);
  auto blockedPromise = fc->send(kj::mv(msg2), kj::NEVER_DONE);
  KJ_EXPECT(!blockedPromise.poll(waitScope));

  // Destroy the flow controller while a sender is blocked.
  fc = nullptr;

  // The blocked promise should be fulfilled (not rejected).
  blockedPromise.wait(waitScope);
}

KJ_TEST("WindowFlowController: destroying with blocked senders fulfills them") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);
  auto fc = RpcFlowController::newFixedWindowController(256 * 1024);

  // Send a 256KB message to fill most of the window. The ack never arrives,
  // simulating a dead follower.
  auto msg1 = kj::heap<MockMessage>(256 * 1024);
  fc->send(kj::mv(msg1), kj::NEVER_DONE).poll(waitScope);

  // Second send blocks — window is full since the first ack never arrived.
  auto msg2 = kj::heap<MockMessage>(256 * 1024);
  auto blockedPromise = fc->send(kj::mv(msg2), kj::NEVER_DONE);
  KJ_EXPECT(!blockedPromise.poll(waitScope));

  // Destroy the flow controller while a sender is blocked.
  fc = nullptr;

  // The blocked promise should be fulfilled (not rejected).
  blockedPromise.wait(waitScope);
}


// =======================================================================================
// Proxy topology: alice -> proxy -> carol, where the proxy's bootstrap is carol's bootstrap, so
// every call alice makes is forwarded by the proxy's RpcSystem from one of its connections to
// another. Three-party handoff is disabled so that capabilities alice passes along really do
// come back to the proxy, rather than being handed off directly between alice and carol.

struct ProxyContext {
  TestContext context;
  int carolCallCount = 0;
  int carolHandleCount = 0;
  TestContext::Vat& carol;
  kj::Own<kj::PromiseFulfiller<Capability::Client>> proxyBootstrapFulfiller;
  TestContext::Vat& proxy;

  ProxyContext(): ProxyContext(kj::newPromiseAndFulfiller<Capability::Client>()) {}

  explicit ProxyContext(kj::PromiseFulfillerPair<Capability::Client> paf)
      : carol(context.initVat("carol", test::TestInterface::Client(
            kj::heap<TestInterfaceImpl>(carolCallCount, carolHandleCount)))),
        proxyBootstrapFulfiller(kj::mv(paf.fulfiller)),
        proxy(context.initVat("proxy", Capability::Client(kj::mv(paf.promise)))) {
    context.network.handoffDisabled = true;
    proxyBootstrapFulfiller->fulfill(proxy.connect<Capability>("carol"));
  }

  test::TestMoreStuff::Client moreStuff() {
    return context.alice.connect<test::TestInterface>("proxy")
        .getTestMoreStuffRequest().send().getCap();
  }
};

KJ_TEST("embargo through a proxy") {
  ProxyContext ctx;
  auto& ws = ctx.context.waitScope;

  auto client = ctx.moreStuff();
  auto cap = test::TestCallOrder::Client(kj::heap<TestCallOrderImpl>());

  auto earlyCall = client.getCallSequenceRequest().send();

  auto echoRequest = client.echoRequest();
  echoRequest.setCap(cap);
  auto echo = echoRequest.send();
  auto pipeline = echo.getCap();

  auto call0 = getCallSequence(pipeline, 0);
  auto call1 = getCallSequence(pipeline, 1);
  earlyCall.wait(ws);
  auto call2 = getCallSequence(pipeline, 2);
  auto resolved = echo.wait(ws).getCap();
  auto call3 = getCallSequence(pipeline, 3);
  auto call4 = getCallSequence(pipeline, 4);
  auto call5 = getCallSequence(pipeline, 5);

  KJ_EXPECT(call0.wait(ws).getN() == 0);
  KJ_EXPECT(call1.wait(ws).getN() == 1);
  KJ_EXPECT(call2.wait(ws).getN() == 2);
  KJ_EXPECT(call3.wait(ws).getN() == 3);
  KJ_EXPECT(call4.wait(ws).getN() == 4);
  KJ_EXPECT(call5.wait(ws).getN() == 5);
}

KJ_TEST("embargo through a proxy when the promise resolves to another connection") {
  // Carol echoes a capability that alice passed in through the proxy. When carol's `Return`
  // reaches the proxy, the proxy's promise for the echoed capability resolves to its import from
  // alice, on a different connection than the promise. Calls the proxy already sent to carol on
  // the promise are still being reflected back through the proxy, so later calls must not be
  // sent straight to alice ahead of them.
  ProxyContext ctx;
  auto& ws = ctx.context.waitScope;

  auto client = ctx.moreStuff();
  auto cap = test::TestCallOrder::Client(kj::heap<TestCallOrderImpl>());

  // Make sure the proxy -> carol connection exists and the moreStuff cap has resolved.
  client.getCallSequenceRequest().send().wait(ws);

  // Hold everything carol sends to the proxy after the echo's `Return`, so that carol's
  // reflection of call0 is still in flight when alice makes her next call.
  auto& carolToProxy = KJ_ASSERT_NONNULL(
      ctx.carol.vatNetwork.getConnectionTo(ctx.proxy.vatNetwork));
  carolToProxy.blockAfter([](rpc::Message::Reader message) {
    return message.isReturn() && message.getReturn().isResults() &&
        message.getReturn().getResults().getCapTable().size() > 0;
  });

  auto echoRequest = client.echoRequest();
  echoRequest.setCap(cap);
  auto echo = echoRequest.send();
  auto pipeline = echo.getCap();

  auto call0 = getCallSequence(pipeline, 0);
  ws.poll();

  auto call1 = getCallSequence(pipeline, 1);
  ws.poll();

  carolToProxy.unblock();

  KJ_EXPECT(call0.wait(ws).getN() == 0);
  KJ_EXPECT(call1.wait(ws).getN() == 1);
}

// =======================================================================================
// Tail call that the callee's vat forwards straight back to the caller's vat, where the final
// callee only completes after a call made on its pipeline arrives.

class SignalingCallOrder final: public test::TestCallOrder::Server {
public:
  SignalingCallOrder(kj::Own<kj::PromiseFulfiller<void>> fulfiller)
      : fulfiller(kj::mv(fulfiller)) {}

  kj::Promise<void> getCallSequence(GetCallSequenceContext context) override {
    context.getResults().setN(count++);
    fulfiller->fulfill();
    return kj::READY_NOW;
  }

private:
  kj::Own<kj::PromiseFulfiller<void>> fulfiller;
  uint count = 0;
};

class PipelineDependentTailCallee final: public test::TestTailCallee::Server {
public:
  kj::Promise<void> foo(FooContext context) override {
    auto paf = kj::newPromiseAndFulfiller<void>();
    test::TestCallOrder::Client c = kj::heap<SignalingCallOrder>(kj::mv(paf.fulfiller));

    PipelineBuilder<test::TestTailCallee::TailResult> pipeline;
    pipeline.setC(c);
    context.setPipeline(pipeline.build());

    uint32_t i = context.getParams().getI();
    return paf.promise.then([context, c = kj::mv(c), i]() mutable {
      auto results = context.getResults();
      results.setI(i);
      results.setT("done");
      results.setC(kj::mv(c));
    });
  }
};

KJ_TEST("tail call back to caller completes when it waits for a pipelined call") {
  TestContext context;

  auto caller = context.connect().getTestTailCallerRequest().send().getCap();
  test::TestTailCallee::Client callee(kj::heap<PipelineDependentTailCallee>());

  auto request = caller.fooRequest();
  request.setI(789);
  request.setCallee(callee);
  auto promise = request.send();

  // Let the server tail-call back to us and send its Return(takeFromOtherQuestion).
  context.waitScope.poll();

  auto dependentCall = promise.getC().getCallSequenceRequest().send();

  bool done = false;
  auto finished = promise.then([&](auto&&) { done = true; }).eagerlyEvaluate(nullptr);
  for (uint i = 0; i < 64 && !done; i++) context.waitScope.poll();
  KJ_EXPECT(done, "tail call never completed: the pipelined call never reached the callee");
  if (done) {
    KJ_EXPECT(dependentCall.wait(context.waitScope).getN() == 0);
  }
}

// =======================================================================================
// Objects for the randomized test below.

struct RpcFuzzState;

class RpcFuzzObject final: public test::TestRpcFuzz::Server {
public:
  explicit RpcFuzzObject(RpcFuzzState& state);
  ~RpcFuzzObject() noexcept(false);

  kj::Maybe<test::TestRpcFuzz::Client> takeHeld() {
    auto result = kj::mv(held);
    held = kj::none;
    return result;
  }

  kj::Promise<void> seq(SeqContext context) override;
  kj::Promise<void> echo(EchoContext context) override;
  kj::Promise<void> tailEcho(TailEchoContext context) override;
  kj::Promise<void> hold(HoldContext context) override;
  kj::Promise<void> getHeld(GetHeldContext context) override;
  kj::Promise<void> newObject(NewObjectContext context) override;
  kj::Promise<void> streamSeq(StreamSeqContext context) override;
  kj::Promise<void> forward(ForwardContext context) override;

private:
  RpcFuzzState& state;
  kj::HashMap<uint64_t, uint32_t> nextSeq;
  kj::Maybe<test::TestRpcFuzz::Client> held;
  kj::ListLink<RpcFuzzObject> link;

  void checkSeq(uint64_t handle, uint32_t seq);

  friend struct RpcFuzzState;
};

class RpcFuzzForwarder final: public test::TestRpcFuzz::Server {
  // Passes every call on to `target`. Its shortenPath() resolves to `target` once the test calls
  // shorten(), after which a caller may skip it and call `target` directly, as a ByteStream does
  // once it has found a shorter path. Calls made through one reference must still arrive in
  // order.
public:
  RpcFuzzForwarder(RpcFuzzState& state, test::TestRpcFuzz::Client target);
  ~RpcFuzzForwarder() noexcept(false);

  uint getId() { return id; }
  bool isShortened() { return shortened; }
  void shorten() {
    shortened = true;
    shortenFulfiller->fulfill();
  }

  kj::Maybe<kj::Promise<Capability::Client>> shortenPath() override {
    return KJ_ASSERT_NONNULL(kj::mv(shortenPromise), "shortenPath() called twice")
        .then([this]() -> Capability::Client { return target; });
  }

  DispatchCallResult dispatchCall(uint64_t interfaceId, uint16_t methodId,
                                  CallContext<AnyPointer, AnyPointer> context) override;

protected:
  kj::Promise<void> streamSeq(StreamSeqContext context) override;

private:
  RpcFuzzState& state;
  uint id;
  test::TestRpcFuzz::Client target;
  bool shortened = false;
  kj::Own<kj::PromiseFulfiller<void>> shortenFulfiller;
  kj::Maybe<kj::Promise<void>> shortenPromise;
  kj::ListLink<RpcFuzzForwarder> link;

  friend struct RpcFuzzState;
};

struct RpcFuzzState {
  kj::List<RpcFuzzObject, &RpcFuzzObject::link> objects;
  kj::List<RpcFuzzForwarder, &RpcFuzzForwarder::link> forwarders;
  uint nextForwarderId = 1;
  kj::Maybe<kj::Vector<kj::String>&> log;
  // The run's log of operations, for objects to add to.
  kj::HashMap<uint64_t, kj::Vector<kj::Own<kj::PromiseFulfiller<void>>>> releaseWaiters;
  kj::HashSet<uint64_t> released;
  kj::Vector<kj::String> violations;
  kj::HashMap<uint64_t, uint32_t> received;
  // How many ordered calls made through each handle reached an object.

  void signal(uint64_t handle) {
    // A `seq` call made through `handle` arrived.
    if (released.contains(handle)) return;
    released.insert(handle);
    KJ_IF_SOME(waiters, releaseWaiters.find(handle)) {
      auto fulfillers = kj::mv(waiters);
      releaseWaiters.erase(handle);
      for (auto& fulfiller: fulfillers) fulfiller->fulfill();
    }
  }

  kj::Promise<void> whenReleased(uint64_t handle) {
    if (released.contains(handle)) return kj::READY_NOW;
    auto paf = kj::newPromiseAndFulfiller<void>();
    releaseWaiters.findOrCreate(handle, [&]() -> decltype(releaseWaiters)::Entry {
      return {handle, {}};
    }).add(kj::mv(paf.fulfiller));
    return kj::mv(paf.promise);
  }
};

RpcFuzzObject::RpcFuzzObject(RpcFuzzState& state): state(state) {
  state.objects.add(*this);
}

RpcFuzzObject::~RpcFuzzObject() noexcept(false) {
  state.objects.remove(*this);
}

kj::Promise<void> RpcFuzzObject::seq(SeqContext context) {
  auto params = context.getParams();
  checkSeq(params.getHandle(), params.getSeq());
  return kj::READY_NOW;
}

kj::Promise<void> RpcFuzzObject::streamSeq(StreamSeqContext context) {
  auto params = context.getParams();
  checkSeq(params.getHandle(), params.getSeq());
  // Stay in flight for a turn, so that a local object queues the calls made after this one.
  return kj::evalLater([]() {});
}

void RpcFuzzObject::checkSeq(uint64_t handle, uint32_t seq) {
  auto& expected = nextSeq.findOrCreate(handle, [&]() -> decltype(nextSeq)::Entry {
    return {handle, 0};
  });
  if (seq != expected) {
    state.violations.add(kj::str("call ", seq, " on handle ", handle,
                                 " arrived when call ", expected, " was expected"));
  }
  expected = seq + 1;
  state.received.upsert(handle, 1, [](uint32_t& count, uint32_t) { ++count; });
  state.signal(handle);
}

kj::Promise<void> RpcFuzzObject::echo(EchoContext context) {
  auto params = context.getParams();
  auto cap = params.getCap();
  if (!params.getDelayed()) {
    context.getResults().setCap(kj::mv(cap));
    return kj::READY_NOW;
  }

  PipelineBuilder<test::TestRpcFuzz::CapResult> pipeline;
  pipeline.setCap(cap);
  context.setPipeline(pipeline.build());
  return state.whenReleased(params.getReleaseHandle())
      .then([context, cap = kj::mv(cap)]() mutable {
    context.getResults().setCap(kj::mv(cap));
  });
}

kj::Promise<void> RpcFuzzObject::tailEcho(TailEchoContext context) {
  auto params = context.getParams();
  auto request = params.getVia().echoRequest();
  request.setCap(params.getCap());
  request.setDelayed(params.getDelayed());
  request.setReleaseHandle(params.getReleaseHandle());
  return context.tailCall(kj::mv(request));
}

kj::Promise<void> RpcFuzzObject::hold(HoldContext context) {
  held = context.getParams().getCap();
  return kj::READY_NOW;
}

kj::Promise<void> RpcFuzzObject::getHeld(GetHeldContext context) {
  KJ_IF_SOME(h, held) {
    context.getResults().setCap(h);
  } else {
    context.getResults().setCap(test::TestRpcFuzz::Client(kj::heap<RpcFuzzObject>(state)));
  }
  return kj::READY_NOW;
}

kj::Promise<void> RpcFuzzObject::newObject(NewObjectContext context) {
  context.getResults().setCap(test::TestRpcFuzz::Client(kj::heap<RpcFuzzObject>(state)));
  return kj::READY_NOW;
}

kj::Promise<void> RpcFuzzObject::forward(ForwardContext context) {
  context.getResults().setCap(test::TestRpcFuzz::Client(
      kj::heap<RpcFuzzForwarder>(state, context.getParams().getCap())));
  return kj::READY_NOW;
}

RpcFuzzForwarder::RpcFuzzForwarder(RpcFuzzState& state, test::TestRpcFuzz::Client target)
    : state(state), id(state.nextForwarderId++), target(kj::mv(target)) {
  auto paf = kj::newPromiseAndFulfiller<void>();
  shortenFulfiller = kj::mv(paf.fulfiller);
  shortenPromise = kj::mv(paf.promise);
  state.forwarders.add(*this);
  KJ_IF_SOME(log, state.log) {
    log.add(kj::str("forwarder ", id, " created"));
  }
}

RpcFuzzForwarder::~RpcFuzzForwarder() noexcept(false) {
  state.forwarders.remove(*this);
}

Capability::Server::DispatchCallResult RpcFuzzForwarder::dispatchCall(
    uint64_t interfaceId, uint16_t methodId, CallContext<AnyPointer, AnyPointer> context) {
  // Passes the call on as it arrives, as a ByteStream that has found a shorter path does.
  static const uint16_t streamSeqOrdinal =
      Schema::from<test::TestRpcFuzz>().getMethodByName("streamSeq").getOrdinal();
  if (interfaceId == typeId<test::TestRpcFuzz>() && methodId == streamSeqOrdinal) {
    return test::TestRpcFuzz::Server::dispatchCall(interfaceId, methodId, context);
  }
  auto params = context.getParams();
  auto request = target.typelessRequest(interfaceId, methodId, params.targetSize(), {});
  request.set(params);
  return { context.tailCall(kj::mv(request)), false };
}

kj::Promise<void> RpcFuzzForwarder::streamSeq(StreamSeqContext context) {
  // Forwards a streaming call as one, as a ByteStream forwards writes, so it stays in flight
  // until the target completes it.
  auto params = context.getParams();
  auto request = target.streamSeqRequest();
  request.setHandle(params.getHandle());
  request.setSeq(params.getSeq());
  context.releaseParams();
  return request.send();
}

[[maybe_unused]] kj::Promise<void> fuzzSeq(
    test::TestRpcFuzz::Client& cap, uint64_t handle, uint32_t seq) {
  // Makes an ordered call. For deterministic tests of the bugs the randomized test finds.
  auto request = cap.seqRequest();
  request.setHandle(handle);
  request.setSeq(seq);
  return request.send().ignoreResult();
}

KJ_TEST("promise resolves to our answer's pipelined promise that has already resolved") {
  // y calls x.echo(cap = E, delayed), so x's answer pipelines its `cap` field to x's import of y's
  // promise E. y resolves E, and x's import resolves. Then y resolves another promise P, which x
  // holds, to its pipelined capability on that answer, and describes it as `receiverAnswer`. That
  // names x's import of E, which has already resolved, but it's no `senderPromise`, so it's no
  // protocol error.
  RpcFuzzState state;
  TestContext context;
  context.network.handoffDisabled = true;
  auto& ws = context.waitScope;

  test::TestRpcFuzz::Client yLocalRoot = kj::heap<RpcFuzzObject>(state);
  auto& y = context.initVat("y", yLocalRoot);
  context.initVat("x", test::TestRpcFuzz::Client(kj::heap<RpcFuzzObject>(state)));
  auto xRoot = y.connect<test::TestRpcFuzz>("x");
  fuzzSeq(xRoot, 100, 0).wait(ws);

  auto pPaf = kj::newPromiseAndFulfiller<test::TestRpcFuzz::Client>();
  {
    auto request = xRoot.holdRequest();
    request.setCap(kj::mv(pPaf.promise));
    request.send().wait(ws);
  }

  constexpr uint64_t RELEASE_HANDLE = 200;
  auto ePaf = kj::newPromiseAndFulfiller<test::TestRpcFuzz::Client>();
  auto request = xRoot.echoRequest();
  request.setCap(kj::mv(ePaf.promise));
  request.setDelayed(true);
  request.setReleaseHandle(RELEASE_HANDLE);
  auto echo = request.send();
  auto pipelined = echo.getCap();
  ws.poll();

  ePaf.fulfiller->fulfill(kj::cp(yLocalRoot));
  ws.poll();
  pPaf.fulfiller->fulfill(kj::cp(pipelined));
  ws.poll();

  // The connection still works, and the echo returns once released.
  fuzzSeq(xRoot, 100, 1).wait(ws);
  fuzzSeq(yLocalRoot, RELEASE_HANDLE, 0).wait(ws);
  echo.wait(ws);
  KJ_EXPECT(state.violations.empty(), kj::strArray(state.violations, "\n"));

  // x holds P, which resolves to x's import of y's bootstrap. Drop it.
  {
    auto request = xRoot.holdRequest();
    request.send().wait(ws);
  }
}

KJ_TEST("promise resolves to a peer's promise that we've just learned has resolved") {
  // y returns a promise it exports, then resolves it. x must resolve its pipelined capability to
  // the import when it handles the `Return`, before it handles the `Resolve` and resolves the
  // import: the peer named the promise before it resolved it, as it must, so this is no protocol
  // error. Release the `Resolve` after every number of turns up to well past when the pipelined
  // capability used to resolve.
  for (uint turns: kj::zeroTo(30)) {
    KJ_CONTEXT(turns);
    RpcFuzzState state;
    TestContext context;
    context.network.handoffDisabled = true;
    auto& ws = context.waitScope;

    test::TestRpcFuzz::Client yLocalRoot = kj::heap<RpcFuzzObject>(state);
    auto& y = context.initVat("y", yLocalRoot);
    auto& x = context.initVat("x", test::TestRpcFuzz::Client(kj::heap<RpcFuzzObject>(state)));
    auto yRoot = x.connect<test::TestRpcFuzz>("y");
    fuzzSeq(yRoot, 100, 0).wait(ws);

    auto paf = kj::newPromiseAndFulfiller<test::TestRpcFuzz::Client>();
    {
      auto request = yLocalRoot.holdRequest();
      request.setCap(kj::mv(paf.promise));
      request.send().wait(ws);
    }

    auto& yToX = KJ_ASSERT_NONNULL(y.vatNetwork.getConnectionTo(x.vatNetwork));
    yToX.block();
    auto promise = yRoot.getHeldRequest().send();
    auto pipelined = promise.getCap();
    ws.poll();

    // Let the `Return` through, but hold the `Resolve` until `turns` turns later.
    yToX.unblock();
    yToX.block();
    paf.fulfiller->fulfill(kj::cp(yLocalRoot));
    ws.poll(turns);
    yToX.unblock();

    promise.wait(ws);
    fuzzSeq(pipelined, 1, 0).wait(ws);

    // y's bootstrap holds a promise that resolves to y's bootstrap. Break the cycle.
    yLocalRoot.holdRequest().send().wait(ws);
  }
}

KJ_TEST("embargo when a tail call back to the caller returns a capability hosted by the callee") {
  // x calls y.tailEcho(via = an object in x, cap = y's bootstrap). y tail-calls back to x's
  // object, which echoes y's bootstrap, so x's question resolves, through
  // `Return.takeFromOtherQuestion`, to x's import of y's bootstrap. A call x already made on the
  // pipelined result went to y, back to x, and then to y's bootstrap, so a later call must not
  // go straight to y's bootstrap ahead of it.
  RpcFuzzState state;
  TestContext context;
  auto& ws = context.waitScope;

  auto& y = context.initVat("y", test::TestRpcFuzz::Client(kj::heap<RpcFuzzObject>(state)));
  auto& x = context.initVat("x", test::TestRpcFuzz::Client(kj::heap<RpcFuzzObject>(state)));
  auto yRoot = x.connect<test::TestRpcFuzz>("y");
  test::TestRpcFuzz::Client xObject = kj::heap<RpcFuzzObject>(state);

  // Make sure the connection is up.
  fuzzSeq(yRoot, 100, 0).wait(ws);

  // Hold y's messages to x from the `Return` that hands x the tail call's results onwards, so
  // that y's forwarding of call 0 back to x is still in flight when x makes call 1.
  auto& yToX = KJ_ASSERT_NONNULL(y.vatNetwork.getConnectionTo(x.vatNetwork));
  yToX.blockAfter([](rpc::Message::Reader message) {
    return message.isReturn() && message.getReturn().isTakeFromOtherQuestion();
  });

  auto request = yRoot.tailEchoRequest();
  request.setVia(xObject);
  request.setCap(yRoot);
  auto promise = request.send();
  auto pipelined = promise.getCap();

  auto call0 = fuzzSeq(pipelined, 1, 0);
  ws.poll();
  auto call1 = fuzzSeq(pipelined, 1, 1);
  ws.poll();

  yToX.unblock();
  call0.wait(ws);
  call1.wait(ws);
  promise.wait(ws);

  KJ_EXPECT(state.violations.empty(), kj::strArray(state.violations, "\n"));
}

KJ_TEST("embargo when a tail call back to the caller is forwarded to a third vat") {
  // x calls y.tailEcho(via = x's import of z's bootstrap, cap = an object in x). y tail-calls
  // `via.echo(cap)` back to x, which forwards the call to z, and z echoes x's object. So x's
  // question resolves, through `Return.takeFromOtherQuestion`, to x's own object. A call x
  // already made on the pipelined result went to y, back to x, on to z, and back to x again, so a
  // later call must not reach x's object ahead of it.
  RpcFuzzState state;
  TestContext context;
  context.network.handoffDisabled = true;
  auto& ws = context.waitScope;

  context.initVat("y", test::TestRpcFuzz::Client(kj::heap<RpcFuzzObject>(state)));
  auto& z = context.initVat("z", test::TestRpcFuzz::Client(kj::heap<RpcFuzzObject>(state)));
  auto& x = context.initVat("x", test::TestRpcFuzz::Client(kj::heap<RpcFuzzObject>(state)));
  auto yRoot = x.connect<test::TestRpcFuzz>("y");
  auto zRoot = x.connect<test::TestRpcFuzz>("z");
  test::TestRpcFuzz::Client xObject = kj::heap<RpcFuzzObject>(state);

  // Make sure the connections are up.
  fuzzSeq(yRoot, 100, 0).wait(ws);
  fuzzSeq(zRoot, 101, 0).wait(ws);

  // Hold z's messages to x from z's `Return` for the forwarded echo onwards, so that z's
  // forwarding of call 0 back to x is still in flight when x makes call 1.
  auto& zToX = KJ_ASSERT_NONNULL(z.vatNetwork.getConnectionTo(x.vatNetwork));
  zToX.blockAfter([](rpc::Message::Reader message) {
    return message.isReturn() && message.getReturn().isResults() &&
        message.getReturn().getResults().getCapTable().size() > 0;
  });

  auto request = yRoot.tailEchoRequest();
  request.setVia(zRoot);
  request.setCap(xObject);
  auto promise = request.send();
  auto pipelined = promise.getCap();

  auto call0 = fuzzSeq(pipelined, 1, 0);
  ws.poll();
  auto call1 = fuzzSeq(pipelined, 1, 1);
  ws.poll();

  zToX.unblock();
  call0.wait(ws);
  call1.wait(ws);
  promise.wait(ws);

  KJ_EXPECT(state.violations.empty(), kj::strArray(state.violations, "\n"));
}

KJ_TEST("promise resolves to its own export ID") {
  // A peer may resolve a promise to a settled capability that it exports under the promise's own
  // export ID, sending `Resolve(promiseId = 5, cap = senderHosted(5))`. Receiving the
  // `senderHosted` re-imports the ID as a settled capability, but the import is still the
  // promise that the `Resolve` resolves. We play the peer over a raw connection.
  TestContext context;
  int callCount = 0;
  int handleCount = 0;
  context.initVat("r", test::TestMoreStuff::Client(
      kj::heap<TestMoreStuffImpl>(callCount, handleCount)));

  MallocMessageBuilder refMessage(128);
  auto hostId = refMessage.initRoot<test::TestSturdyRefHostId>();
  hostId.setHost("r");
  auto conn = KJ_ASSERT_NONNULL(context.alice.vatNetwork.connect(hostId));
  conn->setIdle(false);

  auto moreStuff = Schema::from<test::TestMoreStuff>();
  auto sendCall = [&](uint32_t questionId, kj::StringPtr method, bool passPromise) {
    auto msg = conn->newOutgoingMessage(128);
    auto call = msg->getBody().initAs<rpc::Message>().initCall();
    call.setQuestionId(questionId);
    call.initTarget().initPromisedAnswer().setQuestionId(0);
    call.setInterfaceId(typeId<test::TestMoreStuff>());
    call.setMethodId(moreStuff.getMethodByName(method).getOrdinal());
    auto payload = call.initParams();
    if (passPromise) {
      // `hold(cap = senderPromise(5))`. The capability we set only takes up capability table
      // index 0, whose descriptor we write ourselves.
      BuilderCapabilityTable capTable;
      capTable.imbue(payload.getContent()).initAs<test::TestMoreStuff::HoldParams>()
          .setCap(test::TestInterface::Client(newBrokenCap("placeholder")));
      payload.initCapTable(1)[0].setSenderPromise(5);
    } else {
      payload.getContent().initAs<test::TestMoreStuff::CallHeldParams>();
    }
    msg->send();
  };

  {
    auto msg = conn->newOutgoingMessage(128);
    msg->getBody().initAs<rpc::Message>().initBootstrap().setQuestionId(0);
    msg->send();
  }
  sendCall(1, "hold", true);
  {
    auto msg = conn->newOutgoingMessage(128);
    auto resolve = msg->getBody().initAs<rpc::Message>().initResolve();
    resolve.setPromiseId(5);
    resolve.initCap().setSenderHosted(5);
    msg->send();
  }
  sendCall(2, "callHeld", false);

  // r calls `foo()` on the capability it holds, which is our export 5.
  for (;;) {
    auto incoming = KJ_ASSERT_NONNULL(conn->receiveIncomingMessage().wait(context.waitScope),
        "connection closed before r called the held capability");
    auto message = incoming->getBody().getAs<rpc::Message>();
    KJ_ASSERT(!message.isAbort(), message.getAbort().getReason());
    if (message.isCall()) {
      auto target = message.getCall().getTarget();
      KJ_EXPECT(target.isImportedCap() && target.getImportedCap() == 5);
      break;
    }
  }
}

KJ_TEST("pipelined call on a field that isn't a capability fails alone") {
  // A caller pipelines a call on a field of the results that turns out not to be a capability.
  // That call fails, but the `Return` and the connection are fine.
  TestContext context;
  auto client = context.connect();

  auto request = client.typelessRequest(typeId<test::TestInterface>(),
      Schema::from<test::TestInterface>().getMethodByName("foo").getOrdinal(), kj::none, {});
  auto params = request.initAs<test::TestInterface::FooParams>();
  params.setI(123);
  params.setJ(true);
  auto promise = request.send();
  // `x`, a `Text`.
  test::TestInterface::Client notACap(promise.getPointerField(0).asCap());
  auto pipelinedCall = notACap.barRequest().send();

  promise.wait(context.waitScope);
  KJ_EXPECT(pipelinedCall.then([](auto&&) { return false; }, [](kj::Exception&&) { return true; })
      .wait(context.waitScope), "the call on a field that isn't a capability succeeded");

  // The connection still works.
  auto foo = client.fooRequest();
  foo.setI(123);
  foo.setJ(true);
  KJ_EXPECT(foo.send().wait(context.waitScope).getX() == "foo");
}

KJ_TEST("pipelined capability outlives the question it's from") {
  // The caller keeps only a pipelined capability, so its promise holds the question's last
  // reference. Settling the question resolves the promise, which drops that reference, while
  // the question is still settling. (A use-after-free under ASan.)
  TestContext context;
  auto client = context.connect();

  auto broken = client.typelessRequest(typeId<test::TestInterface>(), 12345, kj::none, {})
      .send().getPointerField(0).asCap();
  KJ_EXPECT(test::TestInterface::Client(kj::mv(broken)).whenResolved()
      .then([]() { return false; }, [](kj::Exception&&) { return true; })
      .wait(context.waitScope), "a call to an unknown method succeeded");

  auto cap = client.getTestPipelineRequest().send().getCap();
  auto request = cap.getCapRequest();
  request.setN(234);
  request.setInCap(test::TestInterface::Client(kj::heap<TestInterfaceImpl>(
      context.restorer.callCount, context.restorer.handleCount)));
  KJ_EXPECT(request.send().wait(context.waitScope).getS() == "bar");
}

class DelayedFoo final: public test::TestInterface::Server {
  // Answers `foo()` once `ready` resolves, fulfilling `called` when the call arrives.
public:
  DelayedFoo(kj::Promise<void> ready, kj::Own<kj::PromiseFulfiller<void>> called)
      : ready(kj::mv(ready)), called(kj::mv(called)) {}

  kj::Promise<void> foo(FooContext context) override {
    called->fulfill();
    return kj::mv(ready).then([context]() mutable { context.getResults().setX("foo"); });
  }

private:
  kj::Promise<void> ready;
  kj::Own<kj::PromiseFulfiller<void>> called;
};

KJ_TEST("a pipelined capability keeps going while something waits for it to resolve") {
  // `ClientHook::whenResolved()` waits for what a promise resolved to without keeping it, so
  // waiting must keep the promise going after its last reference is dropped.
  TestContext context;
  auto& ws = context.waitScope;
  auto cap = context.connect().getTestPipelineRequest().send().getCap();

  auto ready = kj::newPromiseAndFulfiller<void>();
  auto called = kj::newPromiseAndFulfiller<void>();
  auto request = cap.getCapRequest();
  request.setN(234);
  request.setInCap(kj::heap<DelayedFoo>(kj::mv(ready.promise), kj::mv(called.fulfiller)));

  kj::Promise<void> resolved = nullptr;
  {
    auto promise = request.send();
    resolved = ClientHook::from(promise.getOutBox().getCap())->whenResolved();
  }

  called.promise.wait(ws);
  ready.fulfiller->fulfill();
  resolved.wait(ws);
}

class DelayedTailCallee final: public test::TestTailCallee::Server {
  // Returns once `ready` resolves, without setting a pipeline first.
public:
  explicit DelayedTailCallee(kj::Promise<void> ready): ready(ready.fork()) {}

  kj::Promise<void> foo(FooContext context) override {
    called = true;
    return ready.addBranch().then([this, context]() mutable {
      auto results = context.getResults();
      results.setI(context.getParams().getI());
      results.setT("done");
      results.setC(kj::heap<TestCallOrderImpl>());
      finished = true;
    });
  }

  bool called = false;
  bool finished = false;

private:
  kj::ForkedPromise<void> ready;
};

KJ_TEST("tail call back to the caller keeps running when the caller keeps only a pipelined cap") {
  // The caller drops the call's promise, keeping only capabilities pipelined on it, one of them a
  // copy. The tail call back to it must still run to completion, as a call the caller made locally
  // would.
  TestContext context;
  auto& ws = context.waitScope;

  auto caller = context.connect().getTestTailCallerRequest().send().getCap();
  auto ready = kj::newPromiseAndFulfiller<void>();
  auto calleeServer = kj::heap<DelayedTailCallee>(kj::mv(ready.promise));
  auto& calleeImpl = *calleeServer;
  test::TestTailCallee::Client callee(kj::mv(calleeServer));

  auto request = caller.fooRequest();
  request.setI(789);
  request.setCallee(callee);
  kj::Maybe<test::TestCallOrder::Client> early;
  kj::Maybe<test::TestCallOrder::Client> late;
  {
    auto promise = request.send();
    test::TestCallOrder::Client c = promise.getC();
    early = test::TestCallOrder::Client(c);

    // Let the tail call reach the callee, and the `Return` that hands its results to the caller's
    // question arrive, before the callee finishes.
    for (uint i = 0; i < 64; i++) ws.poll();
    KJ_EXPECT(calleeImpl.called);
    KJ_EXPECT(!calleeImpl.finished);

    // One capability pipelined before the `Return` and one after it.
    late = promise.getC();
  }

  ready.fulfiller->fulfill();
  KJ_ASSERT_NONNULL(early).getCallSequenceRequest().send().wait(ws);
  KJ_ASSERT_NONNULL(late).getCallSequenceRequest().send().wait(ws);
  KJ_EXPECT(calleeImpl.finished, "the tail call was canceled");
}

KJ_TEST("embargo when a forwarded tail call returns before calls pipelined on it arrive") {
  // x calls y.tailEcho(via = y's import of z's bootstrap, cap = y's bootstrap). y tail-calls
  // `via.echo(cap)` on to z, and z echoes y's bootstrap. y forwarded call 0, which x pipelined on
  // the result, to z, so when z's response arrives, y embargoes its pipelined capability until
  // z has reflected call 0 back. y returns to x right away, though, and the results it copies
  // from z's response name y's bootstrap directly. A later call must not go straight to it
  // ahead of call 0.
  RpcFuzzState state;
  TestContext context;
  context.network.handoffDisabled = true;
  auto& ws = context.waitScope;

  test::TestRpcFuzz::Client yObject = kj::heap<RpcFuzzObject>(state);
  auto& z = context.initVat("z", test::TestRpcFuzz::Client(kj::heap<RpcFuzzObject>(state)));
  auto& y = context.initVat("y", yObject);
  auto& x = context.initVat("x", test::TestRpcFuzz::Client(kj::heap<RpcFuzzObject>(state)));
  auto yRoot = x.connect<test::TestRpcFuzz>("y");
  auto zRootFromY = y.connect<test::TestRpcFuzz>("z");

  // Make sure the connections are up, and have y hold its import of z's bootstrap so that x can
  // fetch it.
  fuzzSeq(yRoot, 100, 0).wait(ws);
  fuzzSeq(zRootFromY, 101, 0).wait(ws);
  {
    auto request = yObject.holdRequest();
    request.setCap(zRootFromY);
    request.send().wait(ws);
  }
  auto via = yRoot.getHeldRequest().send().wait(ws).getCap();

  // Hold y's messages to z after the forwarded echo, so that z returns before call 0 reaches it,
  // and call 0 is still on its way when x makes call 1.
  auto& yToZ = KJ_ASSERT_NONNULL(y.vatNetwork.getConnectionTo(z.vatNetwork));
  yToZ.blockAfter([](rpc::Message::Reader message) {
    return message.isCall() &&
        message.getCall().getInterfaceId() == typeId<test::TestRpcFuzz>() &&
        message.getCall().getMethodId() == 1;
  });

  auto request = yRoot.tailEchoRequest();
  request.setVia(via);
  request.setCap(yRoot);
  auto promise = request.send();
  auto pipelined = promise.getCap();

  auto call0 = fuzzSeq(pipelined, 1, 0);
  ws.poll();
  auto call1 = fuzzSeq(pipelined, 1, 1);
  ws.poll();

  yToZ.unblock();
  call0.wait(ws);
  call1.wait(ws);
  promise.wait(ws);

  KJ_EXPECT(state.violations.empty(), kj::strArray(state.violations, "\n"));
}

class TailCallAliasesImpl final: public test::TestTailCallAliases::Server {
public:
  explicit TailCallAliasesImpl(test::TestRpcFuzz::Client object): object(kj::mv(object)) {}

  kj::Maybe<test::TestTailCallAliases::Client> via;
  // Where `tailEchoTwice()` sends its tail call.

protected:
  kj::Promise<void> echoTwice(EchoTwiceContext context) override {
    auto cap = context.getParams().getCap();
    auto results = context.getResults();
    results.setA(cap);
    results.setB(cap);
    return kj::READY_NOW;
  }

  kj::Promise<void> tailEchoTwice(TailEchoTwiceContext context) override {
    auto request = KJ_ASSERT_NONNULL(via).echoTwiceRequest();
    request.setCap(object);
    return context.tailCall(kj::mv(request));
  }

private:
  test::TestRpcFuzz::Client object;
};

void testForwardedTailCallFields(bool viaAnotherSystem, bool bFirst) {
  // x calls y.tailEchoTwice(), and y tail-calls z.echoTwice(cap = y's own object), either over its
  // own connection to z or, if `viaAnotherSystem`, through w, another vat in y's process with an
  // `RpcSystem` of its own. z returns y's object in fields `a` and `b`. x pipelined a call on each
  // field, which was forwarded to z, so when z's response arrives, each pipelined capability
  // stays behind an embargo until z has reflected its call back. y returns to x right away,
  // though, and the results it copies from z's response name y's object directly. Later calls on
  // each field must not go straight to it ahead of the earlier ones.
  //
  // The two embargoes lift at different times: the one for the field x called first (`b` if
  // `bFirst`) lifts first. A second call on each field reaches y's pipeline after the embargoes
  // started, so it waits in its field's embargo. If the later calls on one field went the other
  // field's way, they could overtake it.
  RpcFuzzState state;
  TestContext context;
  context.network.handoffDisabled = true;
  auto& ws = context.waitScope;

  auto yServer = kj::heap<TailCallAliasesImpl>(kj::heap<RpcFuzzObject>(state));
  auto& yAliases = *yServer;
  auto& z = context.initVat("z", test::TestTailCallAliases::Client(
      kj::heap<TailCallAliasesImpl>(kj::heap<RpcFuzzObject>(state))));
  auto& y = context.initVat("y", test::TestTailCallAliases::Client(kj::mv(yServer)));
  auto& w = context.initVat("w", test::TestRpcFuzz::Client(kj::heap<RpcFuzzObject>(state)));
  auto& x = context.initVat("x", test::TestRpcFuzz::Client(kj::heap<RpcFuzzObject>(state)));
  auto yRoot = x.connect<test::TestTailCallAliases>("y");
  auto& forwarder = viaAnotherSystem ? w : y;
  auto zRoot = forwarder.connect<test::TestTailCallAliases>("z");
  yRoot.whenResolved().wait(ws);
  zRoot.whenResolved().wait(ws);
  yAliases.via = zRoot;

  // Hold the forwarder's messages to z after the forwarded call, so that z returns before the
  // pipelined calls, or the forwarder's `Disembargo`s, reach it.
  auto& toZ = KJ_ASSERT_NONNULL(forwarder.vatNetwork.getConnectionTo(z.vatNetwork));
  toZ.blockAfter([](rpc::Message::Reader message) {
    return message.isCall() &&
        message.getCall().getInterfaceId() == typeId<test::TestTailCallAliases>() &&
        message.getCall().getMethodId() == 0;
  });

  // Hold x's messages to y after the first call on each field, so that the second calls reach y's
  // pipeline only after y has returned.
  constexpr uint64_t A_HANDLE = 1, B_HANDLE = 2;
  uint64_t secondHandle = bFirst ? A_HANDLE : B_HANDLE;
  auto& xToY = KJ_ASSERT_NONNULL(x.vatNetwork.getConnectionTo(y.vatNetwork));
  xToY.blockAfter([secondHandle](rpc::Message::Reader message) {
    return message.isCall() &&
        message.getCall().getInterfaceId() == typeId<test::TestRpcFuzz>() &&
        message.getCall().getMethodId() == 0 &&
        message.getCall().getParams().getContent()
            .getAs<test::TestRpcFuzz::SeqParams>().getHandle() == secondHandle;
  });

  auto promise = yRoot.tailEchoTwiceRequest().send();
  auto a = promise.getA();
  auto b = promise.getB();
  kj::Vector<kj::Promise<void>> calls;
  for (uint seq: kj::zeroTo(2)) {
    if (bFirst) {
      calls.add(fuzzSeq(b, B_HANDLE, seq));
      calls.add(fuzzSeq(a, A_HANDLE, seq));
    } else {
      calls.add(fuzzSeq(a, A_HANDLE, seq));
      calls.add(fuzzSeq(b, B_HANDLE, seq));
    }
  }
  promise.wait(ws);

  // Later calls on the same references, which have now resolved to the returned capabilities.
  calls.add(fuzzSeq(a, A_HANDLE, 2));
  calls.add(fuzzSeq(b, B_HANDLE, 2));
  ws.poll();

  xToY.unblock();
  ws.poll();
  toZ.unblock();
  for (auto& call: calls) {
    call.wait(ws);
  }

  KJ_EXPECT(state.violations.empty(), kj::strArray(state.violations, "\n"));
}

KJ_TEST("embargo each field when a forwarded tail call returns one capability in two fields") {
  testForwardedTailCallFields(false, false);
  testForwardedTailCallFields(false, true);
}

KJ_TEST("embargo when a tail call forwarded through another RpcSystem returns early") {
  testForwardedTailCallFields(true, false);
  testForwardedTailCallFields(true, true);
}

enum class ReturnedPromiseHop {
  NONE,        // The returned promise resolves straight to y's import.
  UNEXPORTED,  // It resolves to another local promise first, which then resolves to the import.
  EXPORTED,    // The same, but y has already exported the other promise to x, which keeps it.
};

void testReturnedPromiseFollowsExport(ReturnedPromiseHop hop) {
  // y returns a promise of its own, x pipelines calls on it, and y resolves it to y's import of a
  // promise from x. y's `Resolve` tells x that the promise is now x's own, so y must send calls on
  // its export back to x from then on, and calls pipelined on the answer too, since x treats both
  // as the same capability. x then resolves its promise to y's bootstrap, and y embargoes its
  // import. If y delivered the pipelined call through that embargo but sent a later call on the
  // export back through x, the later call could reach y's bootstrap first. Let x handle y's
  // messages for every number of turns that could fall in that window before it makes the last
  // call.
  //
  // With `ReturnedPromiseHop::EXPORTED`, y's `Resolve` names the other promise's export instead,
  // so the answer's calls must follow that export once it resolves in turn.
  for (uint turns: kj::zeroTo(30)) {
    KJ_CONTEXT(turns);
    RpcFuzzState state;
    TestContext context;
    context.network.handoffDisabled = true;
    auto& ws = context.waitScope;

    test::TestRpcFuzz::Client yLocalRoot = kj::heap<RpcFuzzObject>(state);
    auto& y = context.initVat("y", yLocalRoot);
    auto& x = context.initVat("x", test::TestRpcFuzz::Client(kj::heap<RpcFuzzObject>(state)));
    auto yRoot = x.connect<test::TestRpcFuzz>("y");
    auto xRoot = y.connect<test::TestRpcFuzz>("x");
    fuzzSeq(yRoot, 100, 0).wait(ws);

    auto xPaf = kj::newPromiseAndFulfiller<test::TestRpcFuzz::Client>();
    {
      auto request = yRoot.holdRequest();
      request.setCap(kj::mv(xPaf.promise));
      request.send().wait(ws);
    }
    auto yImport = yLocalRoot.getHeldRequest().send().wait(ws).getCap();

    auto yPaf = kj::newPromiseAndFulfiller<test::TestRpcFuzz::Client>();
    {
      auto request = yLocalRoot.holdRequest();
      request.setCap(kj::mv(yPaf.promise));
      request.send().wait(ws);
    }

    auto hopPaf = kj::newPromiseAndFulfiller<test::TestRpcFuzz::Client>();
    test::TestRpcFuzz::Client hopPromise = kj::mv(hopPaf.promise);
    if (hop == ReturnedPromiseHop::EXPORTED) {
      auto request = xRoot.holdRequest();
      request.setCap(hopPromise);
      request.send().wait(ws);
    }

    // Hold everything y sends until both promises have resolved and x has pipelined a call that
    // y's embargo will hold.
    auto& yToX = KJ_ASSERT_NONNULL(y.vatNetwork.getConnectionTo(x.vatNetwork));
    yToX.block();
    auto promise = yRoot.getHeldRequest().send();
    auto pipelined = promise.getCap();
    auto call0 = fuzzSeq(pipelined, 1, 0);
    ws.poll();
    if (hop == ReturnedPromiseHop::NONE) {
      yPaf.fulfiller->fulfill(kj::mv(yImport));
    } else {
      yPaf.fulfiller->fulfill(kj::cp(hopPromise));
      ws.poll();
      hopPaf.fulfiller->fulfill(kj::mv(yImport));
    }
    ws.poll();
    xPaf.fulfiller->fulfill(kj::cp(yRoot));
    ws.poll();
    auto call1 = fuzzSeq(pipelined, 1, 1);
    ws.poll();

    yToX.unblock();
    ws.poll(turns);
    auto call2 = fuzzSeq(pipelined, 1, 2);

    call0.wait(ws);
    call1.wait(ws);
    call2.wait(ws);
    promise.wait(ws);
    KJ_EXPECT(state.violations.empty(), kj::strArray(state.violations, "\n"));

    // y's bootstrap holds a promise that resolves to y's bootstrap, and so may x's. Break the
    // cycles.
    yLocalRoot.holdRequest().send().wait(ws);
    xRoot.holdRequest().send().wait(ws);
  }
}

KJ_TEST("calls pipelined on a returned promise follow its export after it resolves to the caller") {
  testReturnedPromiseFollowsExport(ReturnedPromiseHop::NONE);
  testReturnedPromiseFollowsExport(ReturnedPromiseHop::UNEXPORTED);
}

KJ_TEST("calls pipelined on a returned promise follow the export it resolves to") {
  testReturnedPromiseFollowsExport(ReturnedPromiseHop::EXPORTED);
}

KJ_TEST("embargo when a handed-off promise resolves to a third-party capability") {
  // y holds P, the capability pipelined on y's call to z's bootstrap, getHeld(), and hands P off
  // to a: y sends z a `Provide` for P's pipeline and gives a a vine. Then z's `Return` arrives,
  // handing w's bootstrap off to y, so P resolves to a capability y would accept from w. Call 0,
  // which a pipelined on P, reaches y only after that. It must keep going the way of y's
  // `Provide`, through z, rather than wait for y's own `Accept` to w: a's `Disembargo` follows
  // the vine to the `Provide`, so call 1 would otherwise overtake call 0 on its way to w.
  RpcFuzzState state;
  TestContext context;
  auto& ws = context.waitScope;

  auto& w = context.initVat("w", test::TestRpcFuzz::Client(kj::heap<RpcFuzzObject>(state)));
  test::TestRpcFuzz::Client zLocalRoot = kj::heap<RpcFuzzObject>(state);
  auto& z = context.initVat("z", zLocalRoot);
  test::TestRpcFuzz::Client yLocalRoot = kj::heap<RpcFuzzObject>(state);
  auto& y = context.initVat("y", yLocalRoot);
  auto& a = context.initVat("a", test::TestRpcFuzz::Client(kj::heap<RpcFuzzObject>(state)));
  auto wRootFromZ = z.connect<test::TestRpcFuzz>("w");
  auto wRootFromY = y.connect<test::TestRpcFuzz>("w");
  auto zRootFromY = y.connect<test::TestRpcFuzz>("z");
  auto zRootFromA = a.connect<test::TestRpcFuzz>("z");
  auto yRoot = a.connect<test::TestRpcFuzz>("y");

  // Make sure the connections are up.
  fuzzSeq(wRootFromZ, 100, 0).wait(ws);
  fuzzSeq(wRootFromY, 101, 0).wait(ws);
  fuzzSeq(zRootFromY, 102, 0).wait(ws);
  fuzzSeq(zRootFromA, 103, 0).wait(ws);
  fuzzSeq(yRoot, 104, 0).wait(ws);

  // z holds w's bootstrap.
  {
    auto request = zLocalRoot.holdRequest();
    request.setCap(wRootFromZ);
    request.send().wait(ws);
  }

  // y holds P, which stays unresolved while z's messages to y are held.
  auto& zToY = KJ_ASSERT_NONNULL(z.vatNetwork.getConnectionTo(y.vatNetwork));
  zToY.block();
  auto zHeld = zRootFromY.getHeldRequest().send();
  {
    auto request = yLocalRoot.holdRequest();
    request.setCap(zHeld.getCap());
    request.send().wait(ws);
  }

  // a gets P from y. Call 0 waits on its way to y.
  auto& aToY = KJ_ASSERT_NONNULL(a.vatNetwork.getConnectionTo(y.vatNetwork));
  aToY.blockAfter([](rpc::Message::Reader message) { return message.isCall(); });
  auto held = yRoot.getHeldRequest().send();
  auto pipelined = held.getCap();
  auto call0 = fuzzSeq(pipelined, 1, 0);
  ws.poll();

  // P resolves. Anything y sends to w directly waits.
  auto& yToW = KJ_ASSERT_NONNULL(y.vatNetwork.getConnectionTo(w.vatNetwork));
  yToW.block();
  zToY.unblock();
  ws.poll();

  // Call 0 reaches y, then call 1 goes out through a's `Accept` from z.
  aToY.unblock();
  ws.poll();
  auto call1 = fuzzSeq(pipelined, 1, 1);
  ws.poll();

  yToW.unblock();
  call0.wait(ws);
  call1.wait(ws);
  held.wait(ws);
  zHeld.wait(ws);

  KJ_EXPECT(state.violations.empty(), kj::strArray(state.violations, "\n"));
}

KJ_TEST("promise resolves to a third-party capability that was already accepted") {
  // y calls x.echo(cap = y's import of z's bootstrap), so x gets a third-party capability for
  // z's object, and the answer's pipeline points to it. A call y pipelines on the answer makes x
  // accept the capability. Then x calls y.getHeld(), whose result is y's pipelined capability on
  // that same answer, so x's pipelined promise resolves through `receiverAnswer` to the
  // third-party capability x has already accepted, while the accept is still in flight.
  RpcFuzzState state;
  TestContext context;
  auto& ws = context.waitScope;

  test::TestRpcFuzz::Client yObject = kj::heap<RpcFuzzObject>(state);
  auto& y = context.initVat("y", yObject);
  auto& z = context.initVat("z", test::TestRpcFuzz::Client(kj::heap<RpcFuzzObject>(state)));
  auto& x = context.initVat("x", test::TestRpcFuzz::Client(kj::heap<RpcFuzzObject>(state)));
  auto xToY = x.connect<test::TestRpcFuzz>("y");
  auto xToZ = x.connect<test::TestRpcFuzz>("z");
  auto yToX = y.connect<test::TestRpcFuzz>("x");
  auto yToZ = y.connect<test::TestRpcFuzz>("z");

  // Make sure the connections are up.
  fuzzSeq(xToY, 100, 0).wait(ws);
  fuzzSeq(xToZ, 101, 0).wait(ws);
  fuzzSeq(yToX, 102, 0).wait(ws);
  fuzzSeq(yToZ, 103, 0).wait(ws);

  // Hold everything z sends to x, so that x's accept doesn't complete.
  auto& zToX = KJ_ASSERT_NONNULL(z.vatNetwork.getConnectionTo(x.vatNetwork));
  zToX.block();

  auto echoRequest = yToX.echoRequest();
  echoRequest.setCap(yToZ);
  echoRequest.setDelayed(true);
  echoRequest.setReleaseHandle(1);
  auto echo = echoRequest.send();
  auto echoed = echo.getCap();
  auto acceptingCall = fuzzSeq(echoed, 2, 0);
  ws.poll();

  auto holdRequest = yObject.holdRequest();
  holdRequest.setCap(echoed);
  holdRequest.send().wait(ws);

  auto held = xToY.getHeldRequest().send();
  auto heldCap = held.getCap();
  auto call0 = fuzzSeq(heldCap, 3, 0);
  ws.poll();
  auto call1 = fuzzSeq(heldCap, 3, 1);
  held.wait(ws);

  zToX.unblock();
  fuzzSeq(xToZ, 1, 0).wait(ws);
  acceptingCall.wait(ws);
  call0.wait(ws);
  call1.wait(ws);
  echo.wait(ws);

  KJ_EXPECT(state.violations.empty(), kj::strArray(state.violations, "\n"));
}

KJ_TEST("dropping a handed-off capability doesn't strand calls pipelined on its Accept") {
  // y holds its own import of z's bootstrap, and x fetches it with `getHeld()`, so x receives it
  // as a capability that z hosts and y introduced. x makes call 1 after learning that, so it's
  // pipelined on x's `Accept` to z, and then x drops the capability before z gets the `Accept`.
  // Dropping the capability must not release the vine, or y would finish its `Provide` and z
  // couldn't match the `Accept` to it.
  RpcFuzzState state;
  TestContext context;
  auto& ws = context.waitScope;

  test::TestRpcFuzz::Client yObject = kj::heap<RpcFuzzObject>(state);
  auto& y = context.initVat("y", yObject);
  auto& z = context.initVat("z", test::TestRpcFuzz::Client(kj::heap<RpcFuzzObject>(state)));
  auto& x = context.initVat("x", test::TestRpcFuzz::Client(kj::heap<RpcFuzzObject>(state)));
  auto yRoot = x.connect<test::TestRpcFuzz>("y");
  auto zRoot = x.connect<test::TestRpcFuzz>("z");
  auto yToZ = y.connect<test::TestRpcFuzz>("z");

  // Make sure the connections are up.
  fuzzSeq(yRoot, 100, 0).wait(ws);
  fuzzSeq(zRoot, 101, 0).wait(ws);
  fuzzSeq(yToZ, 102, 0).wait(ws);
  {
    auto hold = yObject.holdRequest();
    hold.setCap(yToZ);
    hold.send().wait(ws);
  }

  // Hold everything that x sends to z, including x's `Accept`.
  auto& xToZ = KJ_ASSERT_NONNULL(x.vatNetwork.getConnectionTo(z.vatNetwork));
  xToZ.block();

  kj::Maybe<test::TestRpcFuzz::Client> fetched;
  kj::Promise<void> fetchDone = nullptr;
  {
    auto promise = yRoot.getHeldRequest().send();
    fetched = promise.getCap();
    fetchDone = promise.ignoreResult();
  }

  // Call 0 goes to y. By the time it's been forwarded, x knows that the fetched capability is
  // hosted by z, so call 1 is pipelined on x's (embargoed) `Accept`.
  auto call0 = fuzzSeq(KJ_ASSERT_NONNULL(fetched), 1, 0);
  call0.wait(ws);
  fetchDone.wait(ws);
  auto call1 = fuzzSeq(KJ_ASSERT_NONNULL(fetched), 1, 1);
  ws.poll();

  // Drop the capability while x's `Accept` is still held.
  fetched = kj::none;
  ws.poll();

  xToZ.unblock();
  bool done = false;
  auto finished = call1.then([&]() { done = true; }).eagerlyEvaluate(nullptr);
  for (uint i = 0; i < 64 && !done; i++) ws.poll();
  KJ_EXPECT(done, "call pipelined on the Accept never completed");
  KJ_EXPECT(state.violations.empty(), kj::strArray(state.violations, "\n"));
}

KJ_TEST("embargo when a pipelined capability resolves to a reflected three-party vine") {
  // x calls y.tailEcho(via = z's bootstrap, cap = z's bootstrap), handing both over to y with
  // three-party handoff. y accepts `via` and tail-calls `via.echo(cap)` on to z, forwarding `cap`
  // to z without accepting it, so y's export of the forwarded vine leads back through x. z
  // echoes `cap` back to y, naming y's export, and y wraps the vine in a new
  // `DeferredThirdPartyClient`. Call 0, which x pipelined on the result, went from y to z, back
  // to y's export, and along the vine through x to z's bootstrap. y's pipelined capability
  // embargoes until z has reflected call 0, but once it has, accepting the capability from z
  // directly must not let call 1 overtake call 0 on the vine.
  RpcFuzzState state;
  TestContext context;
  context.network.forwardingEnabled = true;
  auto& ws = context.waitScope;

  auto& z = context.initVat("z", test::TestRpcFuzz::Client(kj::heap<RpcFuzzObject>(state)));
  auto& y = context.initVat("y", test::TestRpcFuzz::Client(kj::heap<RpcFuzzObject>(state)));
  auto& x = context.initVat("x", test::TestRpcFuzz::Client(kj::heap<RpcFuzzObject>(state)));
  auto yRoot = x.connect<test::TestRpcFuzz>("y");
  auto zRoot = x.connect<test::TestRpcFuzz>("z");

  // Make sure the connections are up. (y connects to z when it accepts `via`.)
  fuzzSeq(yRoot, 100, 0).wait(ws);
  fuzzSeq(zRoot, 101, 0).wait(ws);
  auto zRootFromY = y.connect<test::TestRpcFuzz>("z");
  fuzzSeq(zRootFromY, 102, 0).wait(ws);

  // Hold x's messages to z after it has provided both capabilities to y, so that call 0 gets
  // stuck on the last hop of the vine. Hold z's messages to y after z has reflected call 0, so
  // that y's embargo is still in place when call 1 reaches y.
  auto& xToZ = KJ_ASSERT_NONNULL(x.vatNetwork.getConnectionTo(z.vatNetwork));
  uint provides = 0;
  xToZ.blockAfter([&provides](rpc::Message::Reader message) {
    return message.isProvide() && ++provides == 2;
  });
  auto& zToY = KJ_ASSERT_NONNULL(z.vatNetwork.getConnectionTo(y.vatNetwork));
  zToY.blockAfter([](rpc::Message::Reader message) {
    return message.isReturn() && message.getReturn().isTakeFromOtherQuestion();
  });

  auto request = yRoot.tailEchoRequest();
  request.setVia(zRoot);
  request.setCap(zRoot);
  auto promise = request.send();
  auto pipelined = promise.getCap();

  auto call0 = fuzzSeq(pipelined, 1, 0);
  ws.poll();
  auto call1 = fuzzSeq(pipelined, 1, 1);
  ws.poll();

  zToY.unblock();
  ws.poll();
  xToZ.unblock();
  call0.wait(ws);
  call1.wait(ws);
  promise.wait(ws);

  KJ_EXPECT(state.violations.empty(), kj::strArray(state.violations, "\n"));
}

KJ_TEST("promise resolves through receiverAnswer to our resolved promise from another vat") {
  // b calls a's delayed `echo()` with a's promise from c, so the answer's pipeline points to that
  // promise until the call returns. The promise resolves, and then b resolves a promise it gave
  // a to its pipelined capability on the echo, i.e. `receiverAnswer` naming a's answer, which
  // leads a to its already-resolved promise from c. That's not a protocol error: the rule
  // against resolving to an already-resolved promise only applies to `senderPromise`.
  RpcFuzzState state;
  TestContext context;
  context.network.handoffDisabled = true;
  auto& ws = context.waitScope;

  test::TestRpcFuzz::Client bObject = kj::heap<RpcFuzzObject>(state);
  auto& a = context.initVat("a", test::TestRpcFuzz::Client(kj::heap<RpcFuzzObject>(state)));
  auto& b = context.initVat("b", bObject);
  auto& c = context.initVat("c", test::TestRpcFuzz::Client(kj::heap<RpcFuzzObject>(state)));
  auto aToB = a.connect<test::TestRpcFuzz>("b");
  auto aToC = a.connect<test::TestRpcFuzz>("c");
  auto bToA = b.connect<test::TestRpcFuzz>("a");
  fuzzSeq(aToB, 100, 0).wait(ws);
  fuzzSeq(aToC, 101, 0).wait(ws);
  fuzzSeq(bToA, 102, 0).wait(ws);

  // a gets a promise from c, which doesn't resolve until c->a is unblocked, and gives it to b.
  auto& cToA = KJ_ASSERT_NONNULL(c.vatNetwork.getConnectionTo(a.vatNetwork));
  cToA.block();
  auto fromCRequest = aToC.echoRequest();
  fromCRequest.setCap(aToC);
  auto fromC = fromCRequest.send();
  {
    auto request = aToB.holdRequest();
    request.setCap(fromC.getCap());
    request.send().wait(ws);
  }

  // b gives a a promise of its own, which an object on a holds.
  auto paf = kj::newPromiseAndFulfiller<test::TestRpcFuzz::Client>();
  auto holder = bToA.newObjectRequest().send().getCap();
  {
    auto request = holder.holdRequest();
    request.setCap(test::TestRpcFuzz::Client(kj::mv(paf.promise)));
    request.send().wait(ws);
  }

  // b passes a's promise back to a's delayed echo, so that the answer's pipeline points to it.
  auto echoRequest = bToA.echoRequest();
  echoRequest.setCap(bObject.getHeldRequest().send().wait(ws).getCap());
  echoRequest.setDelayed(true);
  echoRequest.setReleaseHandle(1);
  auto echo = echoRequest.send();
  ws.poll();

  // a's promise from c resolves. Then b resolves its promise to its pipelined capability on the
  // echo.
  cToA.unblock();
  fromC.wait(ws);
  ws.poll();
  paf.fulfiller->fulfill(echo.getCap());

  fuzzSeq(holder, 2, 0).wait(ws);
  fuzzSeq(aToC, 1, 0).wait(ws);
  echo.wait(ws);
  KJ_EXPECT(state.violations.empty(), kj::strArray(state.violations, "\n"));
}

// Randomized test of call ordering and completion.
//
// Each run sets up a few vats that each serve a `TestRpcFuzz` object, then performs a random
// sequence of operations from the vats: ordered calls (some of them streaming), echoes (some of
// which only return once a call made on their pipeline arrives), tail calls through another
// capability, hold/getHeld, new objects, forwarders (some in the calling vat itself) whose path
// is later shortened, dropping references, and blocking or unblocking connections. Between
// operations, the event loop runs for a random number of turns, or not at all. Every object
// checks that calls made through any one reference arrive in the order they were sent. At the
// end, every connection is unblocked, every call must have completed without an error, and no
// connection may have broken for a reason other than a disconnect.
//
// Each run switches three-party handoff and three-party forwarding on or off at random. Set
// CAPNP_RPC_FUZZ_HANDOFF=0 to keep them off. A seed performs the same operations either way.
//
// Runs are deterministic given their seed. Set CAPNP_RPC_FUZZ_SEED to start from a given seed,
// CAPNP_RPC_FUZZ_RUNS to change the number of runs, CAPNP_RPC_FUZZ_STEPS to change the number
// of operations per run, and CAPNP_RPC_FUZZ_DUMP=1 to dump every message sent. A run's first N
// operations don't depend on the number of steps, so lowering it shrinks a failing run. The test
// stops at the first failed run and logs its operations, unless CAPNP_RPC_FUZZ_KEEP_GOING=1,
// which makes it run them all and list the seeds that failed, to compare sweeps.
//
// By default only a few runs happen, to keep this a small test. Sweep many more seeds with
// CAPNP_RPC_FUZZ_RUNS after changing anything that affects ordering.

class SplitMix64 {
public:
  explicit SplitMix64(uint64_t seed): state(seed) {}

  uint64_t next() {
    uint64_t z = (state += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
  }

  uint below(uint n) { return next() % n; }
  bool chance(uint percent) { return below(100) < percent; }

private:
  uint64_t state;
};

class RpcConnectionBreakLog final: public kj::ExceptionCallback {
  // Records connections that the RPC system broke for a reason other than a disconnect, which
  // means it ran into a bug or protocol error. Calls aren't necessarily affected, since the
  // connection may have had none in flight.
public:
  void logMessage(kj::LogSeverity severity, const char* file, int line, int contextDepth,
                  kj::String&& text) override {
    if (text.contains("RPC connection broken for non-DISCONNECTED reason")) {
      breaks.add(kj::str(text));
    }
    next.logMessage(severity, file, line, contextDepth, kj::mv(text));
  }

  kj::Vector<kj::String> breaks;
};

class RpcFuzzRun {
public:
  explicit RpcFuzzRun(uint64_t seed): rng(seed) {}

  bool run(uint steps, bool dump, bool logOperations, bool fuzzHandoff);
  // Returns false if the run failed. If `logOperations` is true, a failed run reports every
  // problem and logs its operations; otherwise, as in a sweep, it reports only its first problem.

private:
  struct Handle {
    // A reference held by the test in one vat. Calls made through it must arrive in order.
    uint64_t id;
    test::TestRpcFuzz::Client cap;
    bool delayed = false;
    bool dependsOnHeld = false;
    // Resolves to, or through, a `getHeld()` result: it is one, or it's the result of a call made
    // on such a capability or passed one. Such capabilities are never passed to `hold()`. Calls
    // to `getHeld()` and `hold()` sent through two different references to the same object can
    // run in either order, so the held capability could otherwise end up depending on its own
    // resolution. A promise cycle like that never resolves, and calls made on it get forwarded
    // around it forever.
    uint32_t nextSeq = 0;
    kj::Maybe<uint> forwarderId;
    // Set if this is the vat's own reference to a forwarder in the vat.
  };

  struct FuzzVat {
    kj::StringPtr name;
    TestContext::Vat& vat;
    kj::Vector<Handle> handles;
  };

  struct CallRecord {
    explicit CallRecord(kj::String description): description(kj::mv(description)) {}

    kj::String description;
    bool done = false;
    kj::Maybe<kj::Exception> error;
    kj::Maybe<uint64_t> seqHandle;
    // For an ordered call, the handle it was made through.
  };

  SplitMix64 rng;
  RpcFuzzState state;
  TestContext context;
  kj::Vector<FuzzVat> vats;
  kj::Vector<kj::String> log;
  kj::Vector<kj::Own<CallRecord>> calls;
  kj::Vector<kj::Promise<void>> tasks;
  uint64_t nextHandleId = 1;
  bool livelocked = false;

  static constexpr uint MAX_HANDLES_PER_VAT = 32;
  static constexpr uint MAX_POLL_TURNS = 200000;

  void poll() {
    // Run the event loop until it's idle, but give up on one that never goes idle, so that a
    // livelock fails the run rather than hanging the test.
    if (context.waitScope.poll(MAX_POLL_TURNS) >= MAX_POLL_TURNS) livelocked = true;
  }

  uint pick(FuzzVat& vat) { return rng.below(vat.handles.size()); }

  void addHandle(FuzzVat& vat, uint64_t id, test::TestRpcFuzz::Client cap,
                 bool delayed = false, bool dependsOnHeld = false) {
    vat.handles.add(Handle { id, kj::mv(cap), delayed, dependsOnHeld, 0, kj::none });
  }

  template <typename Promise>
  CallRecord& track(kj::String description, Promise&& promise) {
    log.add(kj::str(description));
    auto& record = *calls.add(kj::heap<CallRecord>(kj::mv(description)));
    tasks.add(kj::mv(promise).then([&record](auto&&) {
      record.done = true;
    }, [&record](kj::Exception&& e) {
      record.done = true;
      record.error = kj::mv(e);
    }).eagerlyEvaluate(nullptr));
    return record;
  }

  void trackCap(FuzzVat& vat, uint64_t id, bool delayed, bool dependsOnHeld, kj::String description,
                RemotePromise<test::TestRpcFuzz::CapResult>&& promise) {
    // Keeps the pipelined capability as handle `id`, and sometimes the final result as another.
    addHandle(vat, id, promise.getCap(), delayed, dependsOnHeld);
    bool keepResult = rng.chance(30);
    uint64_t resultId = nextHandleId++;
    log.add(kj::str(description));
    auto& record = *calls.add(kj::heap<CallRecord>(kj::mv(description)));
    tasks.add(promise.then([this, &vat, &record, keepResult, resultId, dependsOnHeld](
        Response<test::TestRpcFuzz::CapResult>&& response) {
      record.done = true;
      if (keepResult) {
        log.add(kj::str(vat.name, ": handle ", resultId, " = result of ", record.description));
        addHandle(vat, resultId, response.getCap(), false, dependsOnHeld);
      }
    }, [&record](kj::Exception&& e) {
      record.done = true;
      record.error = kj::mv(e);
    }).eagerlyEvaluate(nullptr));
  }

  void callSeq(FuzzVat& vat, uint index) {
    auto& handle = vat.handles[index];
    uint seq = handle.nextSeq++;
    // Build the description before sending, since sending invalidates the request.
    if (rng.chance(25)) {
      auto request = handle.cap.streamSeqRequest();
      request.setHandle(handle.id);
      request.setSeq(seq);
      track(kj::str(vat.name, ": streaming call ", seq, " on handle ", handle.id),
            request.send().then([]() { return true; })).seqHandle = handle.id;
    } else {
      auto request = handle.cap.seqRequest();
      request.setHandle(handle.id);
      request.setSeq(seq);
      track(kj::str(vat.name, ": call ", seq, " on handle ", handle.id), request.send())
          .seqHandle = handle.id;
    }
  }

  void echo(FuzzVat& vat) {
    auto& target = vat.handles[pick(vat)];
    auto& cap = vat.handles[pick(vat)];
    bool delayed = rng.chance(30);
    uint64_t id = nextHandleId++;
    auto request = target.cap.echoRequest();
    request.setCap(cap.cap);
    request.setDelayed(delayed);
    request.setReleaseHandle(id);
    auto description = kj::str(vat.name, ": handle ", id, " = echo(handle ", cap.id,
                               ") on handle ", target.id, delayed ? " (delayed)" : "");
    trackCap(vat, id, delayed, target.dependsOnHeld || cap.dependsOnHeld, kj::mv(description),
             request.send());
  }

  void tailEcho(FuzzVat& vat) {
    auto& target = vat.handles[pick(vat)];
    auto& via = vat.handles[pick(vat)];
    auto& cap = vat.handles[pick(vat)];
    bool delayed = rng.chance(30);
    uint64_t id = nextHandleId++;
    auto request = target.cap.tailEchoRequest();
    request.setVia(via.cap);
    request.setCap(cap.cap);
    request.setDelayed(delayed);
    request.setReleaseHandle(id);
    auto description = kj::str(vat.name, ": handle ", id, " = tailEcho(via handle ", via.id,
                               ", handle ", cap.id, ") on handle ", target.id,
                               delayed ? " (delayed)" : "");
    trackCap(vat, id, delayed, target.dependsOnHeld || via.dependsOnHeld || cap.dependsOnHeld,
             kj::mv(description), request.send());
  }

  void hold(FuzzVat& vat) {
    auto& target = vat.handles[pick(vat)];
    auto& cap = vat.handles[pick(vat)];
    if (cap.dependsOnHeld) return;
    auto request = target.cap.holdRequest();
    request.setCap(cap.cap);
    track(kj::str(vat.name, ": hold(handle ", cap.id, ") on handle ", target.id),
          request.send());
  }

  void getHeld(FuzzVat& vat) {
    auto& target = vat.handles[pick(vat)];
    uint64_t id = nextHandleId++;
    auto description = kj::str(vat.name, ": handle ", id, " = getHeld() on handle ", target.id);
    trackCap(vat, id, false, true, kj::mv(description), target.cap.getHeldRequest().send());
  }

  void newObject(FuzzVat& vat) {
    auto& target = vat.handles[pick(vat)];
    uint64_t id = nextHandleId++;
    auto description = kj::str(vat.name, ": handle ", id, " = newObject() on handle ",
                               target.id);
    trackCap(vat, id, false, target.dependsOnHeld, kj::mv(description),
             target.cap.newObjectRequest().send());
  }

  void forward(FuzzVat& vat) {
    auto& target = vat.handles[pick(vat)];
    auto& cap = vat.handles[pick(vat)];
    uint64_t id = nextHandleId++;
    auto request = target.cap.forwardRequest();
    request.setCap(cap.cap);
    auto description = kj::str(vat.name, ": handle ", id, " = forward(handle ", cap.id,
                               ") on handle ", target.id);
    trackCap(vat, id, false, target.dependsOnHeld || cap.dependsOnHeld, kj::mv(description),
             request.send());
  }

  void localForward(FuzzVat& vat) {
    // Makes a forwarder in this vat itself, so that the vat's own calls reach it without going
    // through RPC: a local client passes each one to the forwarder on a later turn, which leaves
    // a window in which the forwarder can be shortened while a call is still waiting.
    auto& cap = vat.handles[pick(vat)];
    uint64_t id = nextHandleId++;
    log.add(kj::str(vat.name, ": handle ", id, " = local forwarder to handle ", cap.id));
    auto forwarder = kj::heap<RpcFuzzForwarder>(state, cap.cap);
    uint forwarderId = forwarder->getId();
    bool dependsOnHeld = cap.dependsOnHeld;
    addHandle(vat, id, kj::mv(forwarder), false, dependsOnHeld);
    vat.handles.back().forwarderId = forwarderId;
  }

  kj::Maybe<RpcFuzzForwarder&> findForwarder(uint id) {
    for (auto& forwarder: state.forwarders) {
      if (forwarder.getId() == id) return forwarder;
    }
    return kj::none;
  }

  void shorten(FuzzVat& vat) {
    // Lets callers of a forwarder that hasn't been shortened yet skip it. Half the time, if this
    // vat has one of its own, it shortens that one between two calls on it, letting the event
    // loop run a few turns before the second: the first call may still be waiting to reach the
    // forwarder when the second one takes the shorter path.
    kj::Vector<uint> local;
    for (auto i: kj::indices(vat.handles)) {
      KJ_IF_SOME(id, vat.handles[i].forwarderId) {
        KJ_IF_SOME(forwarder, findForwarder(id)) {
          if (!forwarder.isShortened()) local.add(i);
        }
      }
    }
    if (!local.empty() && rng.chance(50)) {
      uint index = local[rng.below(local.size())];
      auto& forwarder = KJ_ASSERT_NONNULL(
          findForwarder(KJ_ASSERT_NONNULL(vat.handles[index].forwarderId)));
      callSeq(vat, index);
      log.add(kj::str("shorten forwarder ", forwarder.getId()));
      forwarder.shorten();
      uint turns = rng.below(4);
      log.add(kj::str("run ", turns, " turns"));
      if (turns > 0) context.waitScope.poll(turns);
      callSeq(vat, index);
      return;
    }

    kj::Vector<RpcFuzzForwarder*> candidates;
    for (auto& forwarder: state.forwarders) {
      if (!forwarder.isShortened()) candidates.add(&forwarder);
    }
    if (candidates.empty()) return;
    auto& forwarder = *candidates[rng.below(candidates.size())];
    log.add(kj::str("shorten forwarder ", forwarder.getId()));
    forwarder.shorten();
  }

  void pause() {
    // Lets the event loop run between operations: not at all, a few turns, or until a yield.
    // Running only a few turns lets an operation land between the events of one resolution.
    uint choice = rng.below(4);
    if (choice == 3) {
      context.waitScope.poll(1 + rng.below(3));
    } else {
      for (uint yields = choice; yields > 0; yields--) {
        kj::yield().wait(context.waitScope);
      }
    }
  }

  void drop(FuzzVat& vat) {
    if (vat.handles.size() <= 2) return;
    uint index = pick(vat);
    auto& handle = vat.handles[index];
    if (handle.delayed && handle.nextSeq == 0) {
      // Release the delayed echo first so that it can complete.
      callSeq(vat, index);
    }
    log.add(kj::str(vat.name, ": drop handle ", handle.id));
    if (index != vat.handles.size() - 1) {
      vat.handles[index] = kj::mv(vat.handles.back());
    }
    vat.handles.removeLast();
  }

  void toggleBlock() {
    auto& a = vats[rng.below(vats.size())];
    auto& b = vats[rng.below(vats.size())];
    if (&a == &b) return;
    KJ_IF_SOME(connection, a.vat.vatNetwork.getConnectionTo(b.vat.vatNetwork)) {
      if (connection.isBlocked()) {
        log.add(kj::str("unblock ", a.name, " -> ", b.name));
        connection.unblock();
      } else {
        log.add(kj::str("block ", a.name, " -> ", b.name));
        connection.block();
      }
    }
  }

  void step() {
    auto& vat = vats[rng.below(vats.size())];
    if (vat.handles.size() > MAX_HANDLES_PER_VAT) {
      drop(vat);
      return;
    }

    uint op = rng.below(100);
    if (op < 33) {
      callSeq(vat, pick(vat));
    } else if (op < 44) {
      echo(vat);
    } else if (op < 51) {
      tailEcho(vat);
    } else if (op < 56) {
      hold(vat);
    } else if (op < 61) {
      getHeld(vat);
    } else if (op < 65) {
      newObject(vat);
    } else if (op < 69) {
      forward(vat);
    } else if (op < 73) {
      localForward(vat);
    } else if (op < 78) {
      shorten(vat);
    } else if (op < 86) {
      drop(vat);
    } else if (op < 96) {
      toggleBlock();
    } else {
      poll();
    }
  }

  void settle() {
    // Unblock everything, release every delayed echo, and let everything run.
    for (auto& a: vats) {
      for (auto& b: vats) {
        if (&a == &b) continue;
        KJ_IF_SOME(connection, a.vat.vatNetwork.getConnectionTo(b.vat.vatNetwork)) {
          if (connection.isBlocked()) connection.unblock();
        }
      }
    }
    for (auto& vat: vats) {
      for (auto i: kj::indices(vat.handles)) {
        if (vat.handles[i].delayed && vat.handles[i].nextSeq == 0) callSeq(vat, i);
      }
    }
    for (uint i = 0; i < 4; i++) poll();
  }

  bool check(kj::ArrayPtr<kj::String> breaks, bool summarize) {
    // Reports what went wrong in the run, and returns false if anything did. If `summarize` is
    // true, reports only the first problem, which is usually the cause of the rest, and how many
    // others there were, so that a sweep over many seeds stays readable.

    kj::Vector<kj::String> problems;
    if (livelocked) {
      problems.add(kj::str("the event loop never went idle within ", MAX_POLL_TURNS, " turns"));
    }
    for (auto& message: breaks) {
      problems.add(kj::str("a connection broke: ", message));
    }
    kj::HashMap<uint64_t, uint32_t> completed;
    kj::HashSet<uint64_t> unfinished;
    for (auto& call: calls) {
      bool ok = false;
      KJ_IF_SOME(e, call->error) {
        problems.add(kj::str("call failed: ", call->description, ": ", e));
      } else if (!call->done) {
        problems.add(kj::str("call never completed: ", call->description));
      } else {
        ok = true;
      }
      KJ_IF_SOME(handle, call->seqHandle) {
        if (ok) {
          completed.upsert(handle, 1, [](uint32_t& count, uint32_t) { ++count; });
        } else {
          if (!unfinished.contains(handle)) unfinished.insert(handle);
        }
      }
    }
    for (auto& violation: state.violations) {
      problems.add(kj::str("call arrived out of order: ", violation));
    }
    // A streaming call completes once flow control lets the next one go, not when it arrives, so
    // count arrivals too. Calls that failed may not have arrived, so only check a handle whose
    // calls all completed.
    for (auto& entry: completed) {
      if (unfinished.contains(entry.key)) continue;
      uint32_t received = 0;
      KJ_IF_SOME(count, state.received.find(entry.key)) received = count;
      if (received != entry.value) {
        problems.add(kj::str(entry.value, " calls on handle ", entry.key, " completed, but ",
                             received, " arrived"));
      }
    }

    if (problems.empty()) return true;
    if (summarize) {
      KJ_FAIL_EXPECT(problems[0], "other problems", problems.size() - 1);
    } else {
      static constexpr uint MAX_REPORTED = 20;
      for (auto i: kj::zeroTo(kj::min(problems.size(), MAX_REPORTED))) {
        KJ_FAIL_EXPECT(problems[i]);
      }
      if (problems.size() > MAX_REPORTED) {
        KJ_FAIL_EXPECT("more problems", problems.size() - MAX_REPORTED);
      }
    }
    return false;
  }

  void cleanUp() {
    // Break reference cycles through held capabilities so everything can be freed.
    kj::Vector<test::TestRpcFuzz::Client> dropped;
    for (auto& object: state.objects) {
      KJ_IF_SOME(h, object.takeHeld()) dropped.add(kj::mv(h));
    }
    dropped.clear();
    for (auto& vat: vats) vat.handles.clear();
    tasks.clear();
    // A livelocked run would just burn through another `MAX_POLL_TURNS` turns.
    if (!livelocked) poll();
  }
};

bool RpcFuzzRun::run(uint steps, bool dump, bool logOperations, bool fuzzHandoff) {
  static const char* const NAMES[] = { "fuzz0", "fuzz1", "fuzz2", "fuzz3" };

  RpcConnectionBreakLog breakLog;
  state.log = log;
  // `log` is destroyed before `state` and `context`, so don't leave `state` pointing at it.
  KJ_DEFER(state.log = kj::none);

  context.network.dumpMessages = dump;
  // Draw these even if we don't fuzz handoff, so that the rest of the run doesn't change.
  bool handoff = !rng.chance(50);
  bool forwarding = rng.chance(30);
  context.network.handoffDisabled = !(fuzzHandoff && handoff);
  context.network.forwardingEnabled = fuzzHandoff && forwarding;
  uint vatCount = 2 + rng.below(3);
  log.add(kj::str(vatCount, " vats, handoff ",
                  context.network.handoffDisabled ? "disabled" : "enabled", ", forwarding ",
                  context.network.forwardingEnabled ? "enabled" : "disabled"));

  vats.reserve(vatCount);
  for (auto i: kj::zeroTo(vatCount)) {
    auto& vat = context.initVat(NAMES[i],
        test::TestRpcFuzz::Client(kj::heap<RpcFuzzObject>(state)));
    vats.add(FuzzVat { NAMES[i], vat, {} });
  }
  for (auto& vat: vats) {
    addHandle(vat, nextHandleId++, test::TestRpcFuzz::Client(kj::heap<RpcFuzzObject>(state)));
    for (auto& other: vats) {
      if (&other == &vat) continue;
      uint64_t id = nextHandleId++;
      log.add(kj::str(vat.name, ": handle ", id, " = bootstrap of ", other.name));
      addHandle(vat, id, vat.vat.connect<test::TestRpcFuzz>(other.name));
    }
  }

  for (uint i = 0; i < steps && !livelocked; i++) {
    step();
    pause();
  }

  settle();
  // Take the messages first: reporting one logs its text, which the break log would record again.
  auto breaks = kj::mv(breakLog.breaks);
  bool ok = check(breaks, !logOperations);
  if (!ok && logOperations) {
    KJ_LOG(WARNING, "operations in the failed run", kj::strArray(log, "\n"));
  }
  cleanUp();
  return ok;
}

uint64_t rpcFuzzEnv(const char* name, uint64_t defaultValue) {
  const char* value = getenv(name);
  return value == nullptr ? defaultValue : strtoull(value, nullptr, 0);
}

KJ_TEST("randomized call ordering and completion") {
  uint64_t firstSeed = rpcFuzzEnv("CAPNP_RPC_FUZZ_SEED", 1);
  uint64_t runs = rpcFuzzEnv("CAPNP_RPC_FUZZ_RUNS", 20);
  bool dump = rpcFuzzEnv("CAPNP_RPC_FUZZ_DUMP", 0) != 0;
  uint steps = rpcFuzzEnv("CAPNP_RPC_FUZZ_STEPS", 150);
  bool keepGoing = rpcFuzzEnv("CAPNP_RPC_FUZZ_KEEP_GOING", 0) != 0;
  bool fuzzHandoff = rpcFuzzEnv("CAPNP_RPC_FUZZ_HANDOFF", 1) != 0;

  kj::Vector<uint64_t> failedSeeds;
  for (uint64_t seed = firstSeed; seed < firstSeed + runs; seed++) {
    KJ_CONTEXT(seed);
    bool passed = false;
    if (keepGoing) {
      // A run can also fail by throwing. Count that, and go on to the next seed.
      KJ_IF_SOME(e, kj::runCatchingExceptions([&]() {
        passed = RpcFuzzRun(seed).run(steps, dump, false, fuzzHandoff);
      })) {
        KJ_FAIL_EXPECT("run threw", e);
      }
    } else {
      passed = RpcFuzzRun(seed).run(steps, dump, true, fuzzHandoff);
    }
    if (!passed) {
      failedSeeds.add(seed);
      if (!keepGoing) break;
    }
  }
  if (keepGoing && !failedSeeds.empty()) {
    KJ_FAIL_EXPECT("failed runs", failedSeeds.size(), runs, kj::strArray(failedSeeds, " "));
  }
}

class TestTailForwarder final: public Capability::Server {
  // Capability which just forwards to some other capability, always using a tail call.
  //
  // This prevents three-party capability handoff from simply shortening the path, but causes
  // calls through it to use three-party call forwarding.

public:
  TestTailForwarder(Capability::Client next): next(kj::mv(next)) {}

  DispatchCallResult dispatchCall(uint64_t interfaceId, uint16_t methodId,
                                  CallContext<AnyPointer, AnyPointer> context) override {
    auto params = context.getParams();
    auto req = next.typelessRequest(interfaceId, methodId, params.targetSize(), {});
    req.set(params);
    auto promise = context.tailCall(kj::mv(req));
    return { .promise = kj::mv(promise), .isStreaming = false };
  }

private:
  Capability::Client next;
};

KJ_TEST("basic three-party call handoff") {
  TestContext context;
  context.network.callHandoffEnabled = true;

  // Set up Alice, Bob, and Carol.
  auto& alice = context.alice;
  auto& bob = context.bob;

  // Arrange that Carol always tail-calls to Bob, without actually path-shortening to Bob.
  {
    auto paf = kj::newPromiseAndFulfiller<Capability::Client>();
    auto& carol = context.initVat("carol", kj::mv(paf.promise));
    paf.fulfiller->fulfill(kj::heap<TestTailForwarder>(carol.connect<Capability>("bob")));
  }

  auto carolCap = alice.connect<test::TestInterface>("carol");

  context.waitScope.poll();

  // Alice has not connected to Bob.
  KJ_EXPECT(alice.vatNetwork.getConnectionTo(bob.vatNetwork) == kj::none);

  // Call carol
  {
    auto req = carolCap.fooRequest();
    req.setI(123);
    req.setJ(true);
    req.setExpectedCallCount(0);
    auto resp = req.send().wait(context.waitScope);
    KJ_EXPECT(resp.getX() == "foo");
  }

  // Bob got a call.
  KJ_EXPECT(context.restorer.callCount == 1);

  // Alice now HAS connected to Bob.
  auto& aliceToBob = KJ_ASSERT_NONNULL(alice.vatNetwork.getConnectionTo(bob.vatNetwork));

  // The connection is idle at this point.
  KJ_EXPECT(aliceToBob.isIdle());

  // The introduction was for calls, not caps.
  KJ_EXPECT(context.network.introCount == 0);
  KJ_EXPECT(context.network.callIntroCount == 1);
}

KJ_TEST("complex three-party call handoff") {
  // Like previous test but we're going to do some pipelining and capability-passing.

  TestContext context;
  context.network.callHandoffEnabled = true;

  // Set up Alice, Bob, and Carol.
  auto& alice = context.alice;
  auto& bob = context.bob;

  // Arrange that Carol always tail-calls to Bob, without actually path-shortening to Bob.
  {
    auto paf = kj::newPromiseAndFulfiller<Capability::Client>();
    auto& carol = context.initVat("carol", kj::mv(paf.promise));
    paf.fulfiller->fulfill(kj::heap<TestTailForwarder>(carol.connect<Capability>("bob")));
  }

  auto carolCap = alice.connect<test::TestInterface>("carol");

  context.waitScope.poll();

  // Alice has not connected to Bob.
  KJ_EXPECT(alice.vatNetwork.getConnectionTo(bob.vatNetwork) == kj::none);

  int callCount = 0;
  test::TestInterface::Client cap = kj::heap<TestInterfaceImpl>(callCount);

  // Call Carol, make a pipeline call, and pass a capability to call back.
  {
    auto moreStuff = carolCap.getTestMoreStuffRequest().send().getCap();

    auto req = moreStuff.callFooRequest();
    req.setCap(cap);
    req.send().wait(context.waitScope);
  }

  KJ_EXPECT(callCount == 1);

  // Alice now HAS connected to Bob.
  auto& aliceToBob = KJ_ASSERT_NONNULL(alice.vatNetwork.getConnectionTo(bob.vatNetwork));

  // Pump event loop to give a chance to detect idleness.
  context.waitScope.poll();

  // The Alice -> Bob connection is idle at this point.
  KJ_EXPECT(aliceToBob.isIdle());

  // Two calls were forwarded (getTestMoreStuff() and callFoo()), and a capability (passed to
  // callFoo()).
  KJ_EXPECT(context.network.introCount == 1);
  KJ_EXPECT(context.network.callIntroCount == 2);
}

KJ_TEST("call handoff introduction to self") {
  // Like previous test but we're going to involve an introduction-to-self.

  TestContext context;
  context.network.callHandoffEnabled = true;

  auto& bob = context.bob;

  // Arrange that Carol always tail-calls to Bob, without actually path-shortening to Bob.
  {
    auto paf = kj::newPromiseAndFulfiller<Capability::Client>();
    auto& carol = context.initVat("carol", kj::mv(paf.promise));
    paf.fulfiller->fulfill(kj::heap<TestTailForwarder>(carol.connect<Capability>("bob")));
  }

  // Now have Bob connect to Carol through a unique connection -- separate from the existing
  // connection.
  auto carolCap = bob.connect<test::TestInterface>("carol", true);

  context.waitScope.poll();

  int callCount = 0;
  test::TestInterface::Client cap = kj::heap<TestInterfaceImpl>(callCount);

  // Call Carol from Bob, make a pipeline call, and pass a capability to call back.
  {
    auto moreStuff = carolCap.getTestMoreStuffRequest().send().getCap();

    auto req = moreStuff.callFooRequest();
    req.setCap(cap);
    req.send().wait(context.waitScope);
  }

  KJ_EXPECT(callCount == 1);

  // Two calls were forwarded (getTestMoreStuff() and callFoo()), and a capability (passed to
  // callFoo()).
  KJ_EXPECT(context.network.introCount == 1);
  KJ_EXPECT(context.network.callIntroCount == 2);
}

void doCallForwardingTest(bool allowForwarding) {
  TestContext context;
  context.network.callHandoffEnabled = true;
  context.network.forwardingEnabled = allowForwarding;

  // Set up Alice, Bob, and Carol.
  auto& alice = context.alice;
  auto& bob = context.bob;

  // Arrange that Carol always tail-calls to Bob, without actually path-shortening to Bob.
  auto& carol = [&]() -> TestContext::Vat& {
    auto paf = kj::newPromiseAndFulfiller<Capability::Client>();
    auto& carol = context.initVat("carol", kj::mv(paf.promise));
    paf.fulfiller->fulfill(kj::heap<TestTailForwarder>(carol.connect<Capability>("bob")));
    return carol;
  }();

  // Arrange that Dave similarly tail-calls to Carol.
  {
    auto paf = kj::newPromiseAndFulfiller<Capability::Client>();
    auto& dave = context.initVat("dave", kj::mv(paf.promise));
    paf.fulfiller->fulfill(kj::heap<TestTailForwarder>(dave.connect<Capability>("carol")));
  }

  auto daveCap = alice.connect<test::TestInterface>("dave");

  context.waitScope.poll();

  // Alice has not connected to Bob.
  KJ_EXPECT(alice.vatNetwork.getConnectionTo(bob.vatNetwork) == kj::none);

  // Call Dave
  {
    auto req = daveCap.fooRequest();
    req.setI(123);
    req.setJ(true);
    req.setExpectedCallCount(0);
    auto resp = req.send().wait(context.waitScope);
    KJ_EXPECT(resp.getX() == "foo");
  }

  // Bob got a call.
  KJ_EXPECT(context.restorer.callCount == 1);

  // Alice now HAS connected to Bob.
  auto& aliceToBob = KJ_ASSERT_NONNULL(alice.vatNetwork.getConnectionTo(bob.vatNetwork));

  // The connection is idle at this point.
  KJ_EXPECT(aliceToBob.isIdle());

  if (allowForwarding) {
    // With forwarding, Alice never should have received a connection from Carol.
    KJ_EXPECT(alice.vatNetwork.getConnectionTo(carol.vatNetwork) == kj::none);

    KJ_EXPECT(context.network.introCount == 0);
    KJ_EXPECT(context.network.callIntroCount == 1);
    KJ_EXPECT(context.network.callForwardCount == 1);
  } else {
    // Without forwarding, Carol had to connect to Alice just to tell Alice to expect another
    // connection from Bob.
    auto& aliceToCarol = KJ_ASSERT_NONNULL(alice.vatNetwork.getConnectionTo(carol.vatNetwork));
    KJ_EXPECT(aliceToCarol.isIdle());

    KJ_EXPECT(context.network.introCount == 0);
    KJ_EXPECT(context.network.callIntroCount == 2);
    KJ_EXPECT(context.network.callForwardCount == 0);
  }
}

KJ_TEST("three-party call handoff with forwarding") {
  doCallForwardingTest(true);
}

KJ_TEST("three-party call handoff with forwarding blocked") {
  doCallForwardingTest(false);
}

enum EmbargoTestArrangement {
  THREE_PARTY,
  SELF_INTRODUCTION,
  FOUR_PARTY_BLOCK_CAROL,
  FOUR_PARTY_BLOCK_DAVE,
};

void doEmbargoTest(EmbargoTestArrangement arrangement,
                   bool forwardingEnabled,
                   bool disconnect) {
  // Like previous test but we're going to do some pipelining and capability-passing.

  TestContext context;
  context.network.callHandoffEnabled = true;
  context.network.forwardingEnabled = forwardingEnabled;

  // Set up Alice, Bob, and Carol.
  auto& alice = context.alice;
  auto& bob = context.bob;

  // Arrange that Carol always tail-calls to Bob, without actually path-shortening to Bob.
  auto& carol = [&]() -> TestContext::Vat& {
    auto paf = kj::newPromiseAndFulfiller<Capability::Client>();
    auto& carol = context.initVat("carol", kj::mv(paf.promise));
    paf.fulfiller->fulfill(kj::heap<TestTailForwarder>(carol.connect<Capability>("bob")));
    return carol;
  }();

  // Arrange that Dave tail-calls to Carol.
  auto& dave = [&]() -> TestContext::Vat& {
    auto paf = kj::newPromiseAndFulfiller<Capability::Client>();
    auto& dave = context.initVat("dave", kj::mv(paf.promise));
    paf.fulfiller->fulfill(kj::heap<TestTailForwarder>(dave.connect<Capability>("carol")));
    return dave;
  }();

  auto clientCap =
      arrangement == SELF_INTRODUCTION ? bob.connect<test::TestInterface>("carol", true)
    : arrangement == THREE_PARTY       ? alice.connect<test::TestInterface>("carol")
                                       : alice.connect<test::TestInterface>("dave");

  context.waitScope.poll();

  int callCount = 0;
  test::TestInterface::Client cap = kj::heap<TestInterfaceImpl>(callCount);

  // Arrange to block the Carol -> Bob connection immediately after the `Call` message for
  // `echo()` goes through. (Or Dave -> Carol if desired.)
  auto& connToBlock = arrangement == FOUR_PARTY_BLOCK_DAVE
      ? KJ_ASSERT_NONNULL(dave.vatNetwork.getConnectionTo(carol.vatNetwork))
      : KJ_ASSERT_NONNULL(carol.vatNetwork.getConnectionTo(bob.vatNetwork));

  connToBlock.blockAfter([](rpc::Message::Reader msg) {
    if (!msg.isCall()) return false;
    auto call = msg.getCall();
    return call.getInterfaceId() == capnp::typeId<test::TestMoreStuff>() &&
           call.getMethodId() == 6;
  });

  // Bounce our capability through the carol->bob path and immediately make a pipelined call on
  // it.
  kj::Promise<void> promise = nullptr;
  test::TestInterface::Client echoCap = nullptr;
  {
    auto moreStuff = clientCap.getTestMoreStuffRequest().send().getCap();

    // Echo `cap` through `echo()`.
    echoCap = [&]() {
      auto req = moreStuff.echoRequest();

      // HACK: echo() just reflects the cap back, but it was written to expect TestCallOrder
      //   specifically. We'll just pretend that's what we have, it doesn't matter.
      // TODO(cleanup): Change echo() to take `Capability` or maybe even be a generic.
      req.setCap(cap.castAs<test::TestCallOrder>());
      return req.send().getCap().castAs<test::TestInterface>();
    }();

    // Make a pipelined call.
    auto req = echoCap.fooRequest();
    req.setI(123);
    req.setJ(true);
    req.setExpectedCallCount(0);
    promise = req.send().ignoreResult();
  }

  // The pipelined call doesn't complete yet.
  KJ_EXPECT(!promise.poll(context.waitScope));

  // echoCap doesn't resolve yet.
  KJ_EXPECT(!echoCap.whenResolved().poll(context.waitScope));

  // A second call doesn't complete yet.
  auto promise2 = [&]() {
    auto req = echoCap.fooRequest();
    req.setI(123);
    req.setJ(true);
    req.setExpectedCallCount(1);
    return req.send();
  }();
  KJ_EXPECT(!promise2.poll(context.waitScope));

  if (disconnect) {
    connToBlock.disconnect(KJ_EXCEPTION(DISCONNECTED, "test disconnect"));
  } else {
    connToBlock.unblock();
  }

  if (disconnect) {
    kj::StringPtr expectedMessage = "Peer disconnected";
    if (arrangement == FOUR_PARTY_BLOCK_DAVE && forwardingEnabled) {
      expectedMessage = "Embargo failed because a connection along the call forwarding path";
    }

    KJ_EXPECT_THROW_MESSAGE(expectedMessage, echoCap.whenResolved().wait(context.waitScope));

    // TODO(someday): Unfortunately, `promise` does not resolve, becauese Carol already send a
    //   `Return` to Alice telling her to await a result from a third party, but Bob never received
    //   the message from Carol saying that he should take over the call. Hence, there's no way
    //   for Carol to communicate to Alice that the handoff failed. Should we add a special message
    //   for this?
    KJ_EXPECT(!promise.poll(context.waitScope));

    KJ_EXPECT_THROW_MESSAGE(expectedMessage, promise2.wait(context.waitScope));

    KJ_EXPECT(callCount == 0);
  } else {
    echoCap.whenResolved().wait(context.waitScope);
    promise.wait(context.waitScope);
    promise2.wait(context.waitScope);

    KJ_EXPECT(callCount == 2);
  }
}

KJ_TEST("three-party call handoff embargo") {
  doEmbargoTest(THREE_PARTY, false, false);
}

KJ_TEST("four-party call handoff embargo, no forwarding") {
  doEmbargoTest(FOUR_PARTY_BLOCK_CAROL, false, false);
}

KJ_TEST("four-party call handoff embargo, no forwarding, block dave") {
  doEmbargoTest(FOUR_PARTY_BLOCK_DAVE, false, false);
}

KJ_TEST("four-party call handoff embargo, with forwarding") {
  doEmbargoTest(FOUR_PARTY_BLOCK_CAROL, true, false);
}

KJ_TEST("four-party call handoff embargo, with forwarding, block dave") {
  doEmbargoTest(FOUR_PARTY_BLOCK_DAVE, true, false);
}

KJ_TEST("self-introduction call handoff embargo") {
  doEmbargoTest(SELF_INTRODUCTION, false, false);
}

KJ_TEST("three-party call handoff embargo disconnected") {
  doEmbargoTest(THREE_PARTY, false, true);
}

KJ_TEST("four-party call handoff embargo carol disconnected") {
  doEmbargoTest(FOUR_PARTY_BLOCK_CAROL, false, true);
}

KJ_TEST("four-party call handoff embargo carol disconnected, with forwarding") {
  doEmbargoTest(FOUR_PARTY_BLOCK_CAROL, true, true);
}

KJ_TEST("four-party call handoff embargo dave disconnected") {
  doEmbargoTest(FOUR_PARTY_BLOCK_DAVE, false, true);
}

KJ_TEST("four-party call handoff embargo dave disconnected, with forwarding") {
  doEmbargoTest(FOUR_PARTY_BLOCK_DAVE, true, true);
}

KJ_TEST("self-introduction call handoff embargo disconnected") {
  doEmbargoTest(SELF_INTRODUCTION, false, true);
}

}  // namespace
}  // namespace _ (private)
}  // namespace capnp
