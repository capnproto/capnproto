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

#include "schema-loader.h"
#include <kj/compat/gtest.h>
#include "test-util.h"
#include <kj/debug.h>

namespace capnp {
namespace _ {  // private
namespace {

TEST(SchemaLoader, Load) {
  SchemaLoader loader;

  Schema struct32Schema = loader.load(Schema::from<test::TestLists::Struct32>().getProto());

  auto nativeSchema = Schema::from<test::TestLists>();
  Schema testListsSchema = loader.load(nativeSchema.getProto());

  Schema struct8Schema = loader.load(Schema::from<test::TestLists::Struct8>().getProto());
  Schema structPSchema = loader.load(Schema::from<test::TestLists::StructP>().getProto());

  EXPECT_EQ(kj::str(nativeSchema.getProto()), kj::str(testListsSchema.getProto()));

  EXPECT_FALSE(testListsSchema == nativeSchema);
  EXPECT_FALSE(struct32Schema == Schema::from<test::TestLists::Struct32>());
  EXPECT_FALSE(struct8Schema == Schema::from<test::TestLists::Struct8>());
  EXPECT_FALSE(structPSchema == Schema::from<test::TestLists::StructP>());

  EXPECT_TRUE(testListsSchema.getDependency(typeId<test::TestLists::Struct32>()) == struct32Schema);
  EXPECT_TRUE(testListsSchema.getDependency(typeId<test::TestLists::Struct8>()) == struct8Schema);
  EXPECT_TRUE(testListsSchema.getDependency(typeId<test::TestLists::StructP>()) == structPSchema);

  auto struct16Schema = testListsSchema.getDependency(typeId<test::TestLists::Struct16>());
  EXPECT_EQ(0u, struct16Schema.getProto().getStruct().getFields().size());
}

TEST(SchemaLoader, LoadLateUnion) {
  SchemaLoader loader;

  StructSchema schema =
      loader.load(Schema::from<test::TestLateUnion>().getProto()).asStruct();
  loader.load(Schema::from<test::TestLateUnion::TheUnion>().getProto()).asStruct();
  loader.load(Schema::from<test::TestLateUnion::AnotherUnion>().getProto()).asStruct();

  EXPECT_EQ(6,
      schema.getDependency(schema.getFieldByName("theUnion").getProto().getGroup().getTypeId())
            .asStruct().getFieldByName("grault").getProto().getOrdinal().getExplicit());
  EXPECT_EQ(9,
      schema.getDependency(schema.getFieldByName("anotherUnion").getProto().getGroup().getTypeId())
            .asStruct().getFieldByName("corge").getProto().getOrdinal().getExplicit());
  EXPECT_TRUE(schema.findFieldByName("corge") == nullptr);
  EXPECT_TRUE(schema.findFieldByName("grault") == nullptr);
}

TEST(SchemaLoader, LoadUnnamedUnion) {
  SchemaLoader loader;

  StructSchema schema =
      loader.load(Schema::from<test::TestUnnamedUnion>().getProto()).asStruct();

  EXPECT_TRUE(schema.findFieldByName("") == nullptr);

  EXPECT_TRUE(schema.findFieldByName("foo") != nullptr);
  EXPECT_TRUE(schema.findFieldByName("bar") != nullptr);
  EXPECT_TRUE(schema.findFieldByName("before") != nullptr);
  EXPECT_TRUE(schema.findFieldByName("after") != nullptr);
}

TEST(SchemaLoader, Use) {
  SchemaLoader loader;

  StructSchema schema = loader.load(Schema::from<TestAllTypes>().getProto()).asStruct();

  // Also have to load TestEnum.
  loader.load(Schema::from<TestEnum>().getProto());

  {
    MallocMessageBuilder builder;
    auto root = builder.getRoot<DynamicStruct>(schema);

    initDynamicTestMessage(root);
    checkDynamicTestMessage(root.asReader());

    // Can't convert to TestAllTypes because we didn't use loadCompiledTypeAndDependencies().
    EXPECT_ANY_THROW(root.as<TestAllTypes>());

    // But if we reinterpret the raw bytes, it works.
    checkTestMessage(builder.getRoot<TestAllTypes>());
  }

  loader.loadCompiledTypeAndDependencies<TestAllTypes>();

  {
    MallocMessageBuilder builder;
    auto root = builder.getRoot<DynamicStruct>(schema);

    initDynamicTestMessage(root);

    // Now we can actually cast.
    checkTestMessage(root.as<TestAllTypes>());
  }

  // Let's also test TestListDefaults, but as we do so, let's load the compiled types first, to
  // make sure the opposite order works.

  loader.loadCompiledTypeAndDependencies<TestListDefaults>();
  StructSchema testListsSchema = loader.get(typeId<TestListDefaults>()).asStruct();
  EXPECT_TRUE(testListsSchema != Schema::from<TestListDefaults>());

  {
    MallocMessageBuilder builder;
    auto root = builder.getRoot<DynamicStruct>(testListsSchema);

    initDynamicTestLists(root);
    checkDynamicTestLists(root.asReader());

    checkTestMessage(root.as<TestListDefaults>());
  }

  EXPECT_TRUE(loader.load(Schema::from<TestListDefaults>().getProto()) == testListsSchema);

  {
    MallocMessageBuilder builder;
    auto root = builder.getRoot<DynamicStruct>(testListsSchema);

    initDynamicTestLists(root);
    checkTestMessage(root.as<TestListDefaults>());
  }

  // Finally, let's test some unions.
  StructSchema unionSchema = loader.load(Schema::from<TestUnion>().getProto()).asStruct();
  loader.load(Schema::from<TestUnion::Union0>().getProto());
  loader.load(Schema::from<TestUnion::Union1>().getProto());
  {
    MallocMessageBuilder builder;
    auto root = builder.getRoot<DynamicStruct>(unionSchema);

    root.get("union0").as<DynamicStruct>().set("u0f1s16", 123);
    root.get("union1").as<DynamicStruct>().set("u1f0sp", "hello");

    auto reader = builder.getRoot<TestUnion>().asReader();
    EXPECT_EQ(123, reader.getUnion0().getU0f1s16());
    EXPECT_EQ("hello", reader.getUnion1().getU1f0sp());
  }
}

template <typename T>
Schema loadUnderAlternateTypeId(SchemaLoader& loader, uint64_t id) {
  MallocMessageBuilder schemaBuilder;
  schemaBuilder.setRoot(Schema::from<T>().getProto());
  auto root = schemaBuilder.getRoot<schema::Node>();
  root.setId(id);

  if (root.isStruct()) {
    // If the struct contains any self-referential members, change their type IDs as well.
    auto fields = root.getStruct().getFields();
    for (auto field: fields) {
      if (field.isSlot()) {
        auto type = field.getSlot().getType();
        if (type.isStruct() && type.getStruct().getTypeId() == typeId<T>()) {
          type.getStruct().setTypeId(id);
        }
      }
    }
  }

  return loader.load(root);
}

TEST(SchemaLoader, Upgrade) {
  SchemaLoader loader;

  loader.loadCompiledTypeAndDependencies<test::TestOldVersion>();

  StructSchema schema = loader.get(typeId<test::TestOldVersion>()).asStruct();

  EXPECT_EQ(kj::str(Schema::from<test::TestOldVersion>().getProto()),
            kj::str(schema.getProto()));

  loadUnderAlternateTypeId<test::TestNewVersion>(loader, typeId<test::TestOldVersion>());

  // The new version replaced the old.
  EXPECT_EQ(Schema::from<test::TestNewVersion>().getProto().getDisplayName(),
            schema.getProto().getDisplayName());

  // But it is still usable as the old version.
  schema.requireUsableAs<test::TestOldVersion>();
}

TEST(SchemaLoader, Downgrade) {
  SchemaLoader loader;

  loader.loadCompiledTypeAndDependencies<test::TestNewVersion>();

  StructSchema schema = loader.get(typeId<test::TestNewVersion>()).asStruct();

  EXPECT_EQ(kj::str(Schema::from<test::TestNewVersion>().getProto()), kj::str(schema.getProto()));

  loadUnderAlternateTypeId<test::TestOldVersion>(loader, typeId<test::TestNewVersion>());

  // We kept the new version, because the replacement was older.
  EXPECT_EQ(Schema::from<test::TestNewVersion>().getProto().getDisplayName(),
            schema.getProto().getDisplayName());
  schema.requireUsableAs<test::TestNewVersion>();
}

TEST(SchemaLoader, Incompatible) {
  SchemaLoader loader;
  loader.loadCompiledTypeAndDependencies<test::TestListDefaults>();
  EXPECT_NONFATAL_FAILURE(
      loadUnderAlternateTypeId<test::TestAllTypes>(loader, typeId<test::TestListDefaults>()));
}

TEST(SchemaLoader, OutOfBoundsFieldOffset) {
  // A field's offset is a UInt32 taken straight from the schema node. The validator must reject
  // offsets that don't fit within the struct's declared data section, because the layout code
  // (StructBuilder::setDataField) trusts the offset and does no bounds check of its own. An offset
  // near 2^32 used to slip through, because the bounds check evaluated (offset + 1) * bits in
  // 32-bit arithmetic, which wraps around to a small value.
  SchemaLoader loader;

  MallocMessageBuilder builder;
  builder.setRoot(Schema::from<test::TestAllTypes>().getProto());
  auto node = builder.getRoot<schema::Node>();

  bool found = false;
  for (auto field: node.getStruct().getFields()) {
    if (field.isSlot() && field.getSlot().getType().isUint64()) {
      field.getSlot().setOffset(0xffffffffu);
      found = true;
      break;
    }
  }
  ASSERT_TRUE(found);

  EXPECT_NONFATAL_FAILURE(loader.load(node));
}

TEST(SchemaLoader, Enumerate) {
  SchemaLoader loader;
  loader.loadCompiledTypeAndDependencies<TestAllTypes>();
  auto list = loader.getAllLoaded();

  ASSERT_EQ(2u, list.size());
  if (list[0] == loader.get(typeId<TestAllTypes>())) {
    EXPECT_TRUE(list[1] == loader.get(typeId<TestEnum>()));
  } else {
    EXPECT_TRUE(list[0] == loader.get(typeId<TestEnum>()));
    EXPECT_TRUE(list[1] == loader.get(typeId<TestAllTypes>()));
  }
}

TEST(SchemaLoader, EnumerateNoPlaceholders) {
  SchemaLoader loader;
  Schema schema = loader.load(Schema::from<TestDefaults>().getProto());

  {
    auto list = loader.getAllLoaded();
    ASSERT_EQ(1u, list.size());
    EXPECT_TRUE(list[0] == schema);
  }

  Schema dep = schema.getDependency(typeId<TestAllTypes>());

  {
    auto list = loader.getAllLoaded();
    ASSERT_EQ(2u, list.size());
    if (list[0] == schema) {
      EXPECT_TRUE(list[1] == dep);
    } else {
      EXPECT_TRUE(list[0] == dep);
      EXPECT_TRUE(list[1] == schema);
    }
  }
}

class FakeLoaderCallback: public SchemaLoader::LazyLoadCallback {
public:
  FakeLoaderCallback(const schema::Node::Reader node): node(node), loaded(false) {}

  bool isLoaded() { return loaded; }

  void load(const SchemaLoader& loader, uint64_t id) const override {
    if (id == 1234) {
      // Magic "not found" ID.
      return;
    }

    EXPECT_EQ(node.getId(), id);
    EXPECT_FALSE(loaded);
    loaded = true;
    loader.loadOnce(node);
  }

private:
  const schema::Node::Reader node;
  mutable bool loaded = false;
};

TEST(SchemaLoader, LazyLoad) {
  FakeLoaderCallback callback(Schema::from<TestAllTypes>().getProto());
  SchemaLoader loader(callback);

  EXPECT_TRUE(loader.tryGet(1234) == nullptr);

  EXPECT_FALSE(callback.isLoaded());
  Schema schema = loader.get(typeId<TestAllTypes>());
  EXPECT_TRUE(callback.isLoaded());

  EXPECT_EQ(schema.getProto().getDisplayName(),
            Schema::from<TestAllTypes>().getProto().getDisplayName());

  EXPECT_EQ(schema, schema.getDependency(typeId<TestAllTypes>()));
  EXPECT_EQ(schema, loader.get(typeId<TestAllTypes>()));
}

TEST(SchemaLoader, LazyLoadGetDependency) {
  FakeLoaderCallback callback(Schema::from<TestAllTypes>().getProto());
  SchemaLoader loader(callback);

  Schema schema = loader.load(Schema::from<TestDefaults>().getProto());

  EXPECT_FALSE(callback.isLoaded());

  Schema dep = schema.getDependency(typeId<TestAllTypes>());

  EXPECT_TRUE(callback.isLoaded());

  EXPECT_EQ(dep.getProto().getDisplayName(),
            Schema::from<TestAllTypes>().getProto().getDisplayName());

  EXPECT_EQ(dep, schema.getDependency(typeId<TestAllTypes>()));
  EXPECT_EQ(dep, loader.get(typeId<TestAllTypes>()));
}

TEST(SchemaLoader, Generics) {
  SchemaLoader loader;

  StructSchema allTypes = loader.load(Schema::from<TestAllTypes>().getProto()).asStruct();
  StructSchema tap = loader.load(Schema::from<test::TestAnyPointer>().getProto()).asStruct();
  loader.load(Schema::from<test::TestGenerics<>::Inner>().getProto());
  loader.load(Schema::from<test::TestGenerics<>::Inner2<>>().getProto());
  loader.load(Schema::from<test::TestGenerics<>::Interface<>>().getProto());
  loader.load(Schema::from<test::TestGenerics<>::Interface<>::CallResults>().getProto());
  loader.load(Schema::from<test::TestGenerics<>>().getProto());
  StructSchema schema = loader.load(Schema::from<test::TestUseGenerics>().getProto()).asStruct();

  StructSchema branded;

  {
    StructSchema::Field basic = schema.getFieldByName("basic");
    branded = basic.getType().asStruct();

    StructSchema::Field foo = branded.getFieldByName("foo");
    EXPECT_TRUE(foo.getType().asStruct() == allTypes);
    EXPECT_TRUE(foo.getType().asStruct() != tap);

    StructSchema instance2 = branded.getFieldByName("rev").getType().asStruct();
    StructSchema::Field foo2 = instance2.getFieldByName("foo");
    EXPECT_TRUE(foo2.getType().asStruct() == tap);
    EXPECT_TRUE(foo2.getType().asStruct() != allTypes);
  }

  {
    StructSchema inner2 = schema.getFieldByName("inner2").getType().asStruct();

    StructSchema bound = inner2.getFieldByName("innerBound").getType().asStruct();
    Type boundFoo = bound.getFieldByName("foo").getType();
    EXPECT_FALSE(boundFoo.isAnyPointer());
    EXPECT_TRUE(boundFoo.asStruct() == allTypes);

    StructSchema unbound = inner2.getFieldByName("innerUnbound").getType().asStruct();
    Type unboundFoo = unbound.getFieldByName("foo").getType();
    EXPECT_TRUE(unboundFoo.isAnyPointer());
  }

  {
    InterfaceSchema cap = schema.getFieldByName("genericCap").getType().asInterface();
    InterfaceSchema::Method method = cap.getMethodByName("call");

    StructSchema inner2 = method.getParamType();
    StructSchema bound = inner2.getFieldByName("innerBound").getType().asStruct();
    Type boundFoo = bound.getFieldByName("foo").getType();
    EXPECT_FALSE(boundFoo.isAnyPointer());
    EXPECT_TRUE(boundFoo.asStruct() == allTypes);
    EXPECT_TRUE(inner2.getFieldByName("baz").getType().isText());

    StructSchema results = method.getResultType();
    EXPECT_TRUE(results.getFieldByName("qux").getType().isData());

    EXPECT_TRUE(results.getFieldByName("gen").getType().asStruct() == branded);
  }
}

TEST(SchemaLoader, LoadStreaming) {
  SchemaLoader loader;

  InterfaceSchema schema =
      loader.load(Schema::from<test::TestStreaming>().getProto()).asInterface();

  auto results = schema.getMethodByName("doStreamI").getResultType();
  KJ_EXPECT(results.isStreamResult());
  KJ_EXPECT(results.getShortDisplayName() == "StreamResult", results.getShortDisplayName());
}

KJ_TEST("SchemaLoader placeholders are assumed to have caps") {
  // Load TestCycle*NoCaps, but don't load its dependency TestAllTypes, so the loader has to assume
  // there may be caps.
  {
    SchemaLoader loader;
    Schema schemaA = loader.load(Schema::from<test::TestCycleANoCaps>().getProto());
    Schema schemaB = loader.load(Schema::from<test::TestCycleBNoCaps>().getProto());
    loader.computeOptimizationHints();

    KJ_EXPECT(schemaA.asStruct().mayContainCapabilities());
    KJ_EXPECT(schemaB.asStruct().mayContainCapabilities());
  }

  // Try again, but actually load TestAllTypes. Now we recognize there's no caps.
  {
    SchemaLoader loader;
    Schema schemaA = loader.load(Schema::from<test::TestCycleANoCaps>().getProto());
    Schema schemaB = loader.load(Schema::from<test::TestCycleBNoCaps>().getProto());
    loader.load(Schema::from<TestAllTypes>().getProto());
    loader.computeOptimizationHints();

    KJ_EXPECT(!schemaA.asStruct().mayContainCapabilities());
    KJ_EXPECT(!schemaB.asStruct().mayContainCapabilities());
  }

  // NOTE: computeOptimizationHints() is also tested in `schema-test.c++` where we test that
  //   various compiled types have the correct hints, which relies on the code generator having
  //   computed the hints.
}


// Hand-built nodes for the group-scope regression tests below. Each builder fills `message` and
// returns its root, ready to pass to SchemaLoader::load().
//
// The ids are arbitrary, with the high bit set like compiler-generated ids. The tests assemble
// these two shapes, where `g: group X` is a field whose type is the group node X:
//
//   single-level                        nested
//
//   kRootId: struct, 1 data word        kRootId: struct, 1 data word
//     g: group kGroupId                   g: group kGroupId
//                                       kGroupId: group, 1 data word
//   kGroupId: leaf group, 3 data words    g: group kInnerId
//     x: UInt64 at word 2               kInnerId: leaf group, 3 data words
//                                         x: UInt64 at word 2
//
// A test passes each group its true scope, or kDecoyId (a struct with no fields) to misscope it.
// A group shares the storage of the struct at the root of its chain, so Root is deliberately
// declared smaller than the leaf, and the leaf's only field sits past Root's declared size:
//
//   data word:  |    0    |    1    |    2    |
//   Root:       |declared |<--- must grow --->|
//   leaf group: |         |         |    x    |
//
// The loader must grow Root to three words; if it doesn't, writing x through a builder of Root
// writes past the end of Root's allocation.
namespace {
constexpr uint64_t kRootId = 0xa000000000000001ull;   // top-level struct: the allocation root
constexpr uint64_t kGroupId = 0xa000000000000002ull;  // group directly inside Root
constexpr uint64_t kInnerId = 0xa000000000000003ull;  // group nested inside kGroupId
constexpr uint64_t kDecoyId = 0xa000000000000004ull;  // unrelated struct used as a false scope

schema::Node::Struct::Builder initStructNode(
    MallocMessageBuilder& message, uint64_t id, kj::StringPtr name, uint dataWordCount) {
  auto node = message.initRoot<schema::Node>();
  node.setId(id);
  node.setDisplayName(name);
  auto structNode = node.initStruct();
  structNode.setDataWordCount(dataWordCount);
  structNode.setPointerCount(0);
  return structNode;
}

void markGroup(MallocMessageBuilder& message, uint64_t scopeId) {
  auto node = message.getRoot<schema::Node>();
  node.setScopeId(scopeId);
  node.getStruct().setIsGroup(true);
}

void addGroupField(schema::Node::Struct::Builder structNode, uint64_t groupId) {
  auto field = structNode.initFields(1)[0];
  field.setName("g");
  field.setCodeOrder(0);
  field.initGroup().setTypeId(groupId);
}

schema::Node::Reader plainStruct(MallocMessageBuilder& message, uint64_t id, kj::StringPtr name) {
  // A one-word struct with no fields.
  initStructNode(message, id, name, 1);
  return message.getRoot<schema::Node>().asReader();
}

schema::Node::Reader structWithGroup(
    MallocMessageBuilder& message, uint64_t id, kj::StringPtr name, uint64_t groupId) {
  // A one-word struct whose only field is a group of type `groupId`.
  addGroupField(initStructNode(message, id, name, 1), groupId);
  return message.getRoot<schema::Node>().asReader();
}

schema::Node::Reader groupWithGroup(MallocMessageBuilder& message, uint64_t id,
                                    kj::StringPtr name, uint64_t scopeId, uint64_t groupId) {
  // A one-word group, scoped to `scopeId`, whose only field is a nested group of type `groupId`.
  addGroupField(initStructNode(message, id, name, 1), groupId);
  markGroup(message, scopeId);
  return message.getRoot<schema::Node>().asReader();
}

schema::Node::Reader leafGroup(
    MallocMessageBuilder& message, uint64_t id, kj::StringPtr name, uint64_t scopeId) {
  // A three-word group, scoped to `scopeId`, whose only field is a UInt64 at offset 2: in bounds
  // for the group's own size but outside any one-word struct the group might be attached to.
  auto field = initStructNode(message, id, name, 3).initFields(1)[0];
  field.setName("x");
  field.setCodeOrder(0);
  auto slot = field.initSlot();
  slot.setOffset(2);
  slot.initType().setUint64();
  slot.initDefaultValue().setUint64(0);
  markGroup(message, scopeId);
  return message.getRoot<schema::Node>().asReader();
}

uint dataWordCount(const SchemaLoader& loader, uint64_t id) {
  return loader.get(id).getProto().getStruct().getDataWordCount();
}

void expectRejected(const SchemaLoader& loader, uint64_t id) {
  // Checks that the node loaded under `id` was rejected. With exceptions, the rejected load threw,
  // so nothing was loaded. Without them, the loader recovered by loading an empty struct in its
  // place, which has no fields that could reach past anyone's allocation.
  KJ_IF_MAYBE(schema, loader.tryGet(id)) {
    EXPECT_EQ(0u, schema->getProto().getStruct().getFields().size());
  }
}
}  // namespace

TEST(SchemaLoader, GroupScopeMismatchRejectedGroupFirst) {
  // A group may not be attached to a struct other than the one that references it as a field.
  // Here the group claims the decoy as its scope, but Root is the struct that actually references
  // it. Root must be rejected rather than loaded smaller than the group it embeds -- otherwise
  // DynamicStruct::Builder writes through the group would land outside Root's allocation.
  SchemaLoader loader;
  MallocMessageBuilder decoy, group, root;

  loader.load(plainStruct(decoy, kDecoyId, "Decoy"));
  loader.load(leafGroup(group, kGroupId, "Root.g", kDecoyId));
  EXPECT_NONFATAL_FAILURE(loader.load(structWithGroup(root, kRootId, "Root", kGroupId)));

  expectRejected(loader, kRootId);
}

TEST(SchemaLoader, GroupScopeMismatchRejectedOuterFirst) {
  // Same invariant, opposite load order: the mismatch must be caught when the group itself loads.
  SchemaLoader loader;
  MallocMessageBuilder root, decoy, group;

  loader.load(structWithGroup(root, kRootId, "Root", kGroupId));
  loader.load(plainStruct(decoy, kDecoyId, "Decoy"));
  EXPECT_NONFATAL_FAILURE(loader.load(leafGroup(group, kGroupId, "Root.g", kDecoyId)));

  // Neither Root nor the decoy may have been grown to the group's declared size.
  EXPECT_EQ(1u, dataWordCount(loader, kRootId));
  EXPECT_EQ(1u, dataWordCount(loader, kDecoyId));
}

TEST(SchemaLoader, GroupScopeMatchGrowsParent) {
  // A correctly scoped group must still load, and must grow its one-word parent to hold it.
  SchemaLoader loader;
  MallocMessageBuilder group, root;

  loader.load(leafGroup(group, kGroupId, "Root.g", kRootId));
  loader.load(structWithGroup(root, kRootId, "Root", kGroupId));

  EXPECT_LE(3u, dataWordCount(loader, kRootId));
  EXPECT_EQ(1u, loader.get(kRootId).getProto().getStruct().getFields().size());
}

TEST(SchemaLoader, NestedGroupSizeGrowsRootParent) {
  // Root contains group g (scoped to Root), which contains group inner (scoped to g). Every
  // scopeId is legitimate, but g declares one data word while inner declares three. A group shares
  // its enclosing scope's storage, so inner's size must propagate past g all the way to Root;
  // otherwise a builder of Root would write inner's slot outside Root's allocation. Loading
  // outer-to-inner exercises the propagation that happens when inner grows the already-loaded g.
  SchemaLoader loader;
  MallocMessageBuilder root, group, inner;

  loader.load(structWithGroup(root, kRootId, "Root", kGroupId));
  loader.load(groupWithGroup(group, kGroupId, "Root.g", kRootId, kInnerId));
  loader.load(leafGroup(inner, kInnerId, "Root.g.inner", kGroupId));

  EXPECT_LE(3u, dataWordCount(loader, kRootId));
}

TEST(SchemaLoader, NestedGroupSizeGrowsRootParentInnerFirst) {
  // Same schema, inner-to-outer, so each group instead pushes its size onto its scope as it loads.
  SchemaLoader loader;
  MallocMessageBuilder inner, group, root;

  loader.load(leafGroup(inner, kInnerId, "Root.g.inner", kGroupId));
  loader.load(groupWithGroup(group, kGroupId, "Root.g", kRootId, kInnerId));
  loader.load(structWithGroup(root, kRootId, "Root", kGroupId));

  EXPECT_LE(3u, dataWordCount(loader, kRootId));
}

TEST(SchemaLoader, NestedGroupMisscopedInnerRejected) {
  // The inner group names the decoy as its scope instead of its true parent g. It must be
  // rejected, and the real parents must stay at their declared one-word size.
  SchemaLoader loader;
  MallocMessageBuilder decoy, root, group, inner;

  loader.load(plainStruct(decoy, kDecoyId, "Decoy"));
  loader.load(structWithGroup(root, kRootId, "Root", kGroupId));
  loader.load(groupWithGroup(group, kGroupId, "Root.g", kRootId, kInnerId));
  EXPECT_NONFATAL_FAILURE(loader.load(leafGroup(inner, kInnerId, "Root.g.inner", kDecoyId)));

  expectRejected(loader, kInnerId);
  EXPECT_EQ(1u, dataWordCount(loader, kRootId));
  EXPECT_EQ(1u, dataWordCount(loader, kGroupId));
}

// The tests below are imported from the upstream draft advisory fix for this vulnerability. They
// use real schema types rather than hand-built nodes and cover the parts of the group-scope
// invariant that the nested-group tests above do not: native (compiled-in) schema validation,
// node-kind replacement, a zero-id parent, placeholder recovery, and a legitimate load that must
// still be accepted.

// Counts recoverable exceptions instead of throwing, to test the recovery path that a loader
// running with exceptions disabled takes.
class SwallowRecoverableExceptions final: public kj::ExceptionCallback {
public:
  void onRecoverableException(kj::Exception&&) override {
    ++count;
  }

  uint count = 0;
};

// Swallows only the first recoverable exception and lets any later one throw, asserting that a
// load hits exactly one.
class SwallowFirstRecoverableException final: public kj::ExceptionCallback {
public:
  void onRecoverableException(kj::Exception&& exception) override {
    if (swallowed) {
      ExceptionCallback::onRecoverableException(kj::mv(exception));
    } else {
      swallowed = true;
      ++count;
    }
  }

  uint count = 0;

private:
  bool swallowed = false;
};

// TheUnion, rescoped to TestAllTypes, conflicts with TestLateUnion referencing it as a group.
TEST(SchemaLoader, GroupScopeMismatchWithGroupLoadedFirst) {
  MallocMessageBuilder builder;
  builder.setRoot(Schema::from<test::TestLateUnion::TheUnion>().getProto());
  auto group = builder.getRoot<schema::Node>();
  group.setScopeId(typeId<TestAllTypes>());

  SchemaLoader loader;
  loader.load(group);
  EXPECT_NONFATAL_FAILURE(loader.load(Schema::from<test::TestLateUnion>().getProto()));
}

TEST(SchemaLoader, GroupScopeMismatchWithParentLoadedFirst) {
  MallocMessageBuilder builder;
  builder.setRoot(Schema::from<test::TestLateUnion::TheUnion>().getProto());
  auto group = builder.getRoot<schema::Node>();
  group.setScopeId(typeId<TestAllTypes>());

  SchemaLoader loader;
  loader.load(Schema::from<test::TestLateUnion>().getProto());
  EXPECT_NONFATAL_FAILURE(loader.load(group));
}

// A binary parent (TestLateUnion re-ided as TestAllTypes) claims TheUnion; the compiled-in
// TheUnion, scoped to the real TestLateUnion, must then be rejected.
TEST(SchemaLoader, GroupScopeMismatchWithNativeGroupLoadedSecond) {
  MallocMessageBuilder builder;
  builder.setRoot(Schema::from<test::TestLateUnion>().getProto());
  auto parent = builder.getRoot<schema::Node>();
  parent.setId(typeId<TestAllTypes>());

  SchemaLoader loader;
  loader.load(parent);
  EXPECT_NONFATAL_FAILURE(
      loader.loadCompiledTypeAndDependencies<test::TestLateUnion::TheUnion>());
}

// Same, recovering: the group stays a placeholder scoped to the binary parent that claimed it.
TEST(SchemaLoader, GroupScopeMismatchWithNativeGroupLoadedSecondWithoutExceptions) {
  MallocMessageBuilder builder;
  builder.setRoot(Schema::from<test::TestLateUnion>().getProto());
  auto parent = builder.getRoot<schema::Node>();
  parent.setId(typeId<TestAllTypes>());

  SchemaLoader loader;
  loader.load(parent);

  SwallowRecoverableExceptions callback;
  loader.loadCompiledTypeAndDependencies<test::TestLateUnion::TheUnion>();

  auto group = loader.get(typeId<test::TestLateUnion::TheUnion>()).getProto();
  EXPECT_TRUE(group.isStruct());
  EXPECT_TRUE(group.getStruct().getIsGroup());
  EXPECT_EQ(typeId<TestAllTypes>(), group.getScopeId());
  EXPECT_EQ(1, callback.count);
}

// A binary struct uses TheUnion's id as an enum type, creating an enum placeholder under that
// id. The compiled-in TestLateUnion, which references the id as a group, must be rejected.
TEST(SchemaLoader, NativeGroupRejectsWrongKindPlaceholderWithoutExceptions) {
  MallocMessageBuilder builder;
  builder.setRoot(Schema::from<TestAllTypes>().getProto());
  auto node = builder.getRoot<schema::Node>();
  bool found = false;
  for (auto field: node.getStruct().getFields()) {
    if (field.isSlot() && field.getSlot().getType().isEnum()) {
      field.getSlot().getType().getEnum().setTypeId(
          typeId<test::TestLateUnion::TheUnion>());
      found = true;
      break;
    }
  }
  ASSERT_TRUE(found);

  SchemaLoader loader;
  loader.load(node);

  SwallowRecoverableExceptions callback;
  loader.loadCompiledTypeAndDependencies<test::TestLateUnion>();

  auto loaded = loader.get(typeId<test::TestLateUnion>()).asStruct();
  EXPECT_EQ(0, loaded.getFields().size());
  EXPECT_EQ(1, callback.count);
}

// An enum loaded under a bound group's id must not replace the group.
TEST(SchemaLoader, GroupCannotBeReplacedByAnotherNodeKindWithoutExceptions) {
  SchemaLoader loader;
  auto parent = loader.load(Schema::from<test::TestLateUnion>().getProto()).asStruct();
  auto groupId = parent.getFieldByName("theUnion").getProto().getGroup().getTypeId();

  MallocMessageBuilder builder;
  builder.setRoot(Schema::from<TestEnum>().getProto());
  auto replacement = builder.getRoot<schema::Node>();
  replacement.setId(groupId);

  SwallowRecoverableExceptions callback;
  loader.load(replacement);

  EXPECT_TRUE(loader.get(groupId).getProto().isStruct());
  EXPECT_EQ(1, callback.count);
}

// A struct with id 0 cannot own a group, since 0 means "no scope".
TEST(SchemaLoader, GroupCannotReferenceParentWithZeroIdWithoutExceptions) {
  MallocMessageBuilder builder;
  builder.setRoot(Schema::from<test::TestLateUnion>().getProto());
  auto parent = builder.getRoot<schema::Node>();
  parent.setId(0);

  SchemaLoader loader;
  SwallowFirstRecoverableException callback;
  auto loaded = loader.load(parent).asStruct();

  EXPECT_EQ(0, loaded.getFields().size());
  EXPECT_EQ(1, callback.count);
}

// A legitimate schema evolution -- replacing the group field with a compatible slot -- must still
// load, as must the group afterwards.
TEST(SchemaLoader, GroupScopeAllowsCompatibleSlotReplacement) {
  SchemaLoader loader;
  loader.load(Schema::from<test::TestLateUnion>().getProto());

  MallocMessageBuilder builder;
  builder.setRoot(Schema::from<test::TestLateUnion>().getProto());
  auto parent = builder.getRoot<schema::Node>();
  auto field = parent.getStruct().getFields()[3];
  auto groupField = Schema::from<test::TestLateUnion::TheUnion>()
                        .getProto().getStruct().getFields()[0].getSlot();
  auto slot = field.initSlot();
  slot.setType(groupField.getType());
  slot.setDefaultValue(groupField.getDefaultValue());
  slot.setOffset(groupField.getOffset());

  loader.load(parent);
  loader.load(Schema::from<test::TestLateUnion::TheUnion>().getProto());
}

// Root claims TestEnum's id as a group field, so the compiled-in TestEnum must not load under that
// id; otherwise Root's group field would have an enum as its type.
TEST(SchemaLoader, NativeNonStructRejectedUnderGroupIdWithoutExceptions) {
  SchemaLoader loader;
  MallocMessageBuilder root;
  loader.load(structWithGroup(root, kRootId, "Root", typeId<TestEnum>()));

  SwallowRecoverableExceptions callback;
  loader.loadCompiledTypeAndDependencies<TestEnum>();

  auto loaded = loader.get(typeId<TestEnum>()).getProto();
  EXPECT_TRUE(loaded.isStruct());
  EXPECT_TRUE(loaded.getStruct().getIsGroup());
  EXPECT_EQ(kRootId, loaded.getScopeId());
  EXPECT_EQ(1, callback.count);
}

}  // namespace
}  // namespace _ (private)
}  // namespace capnp
