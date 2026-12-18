// Copyright (c) 2021 Cloudflare, Inc. and contributors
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

#include "list.h"
#include <kj/test.h>

namespace kj {
namespace {

struct TestElement {
  int i;
  ListLink<TestElement> link;

  TestElement(int i): i(i) {}
};

KJ_TEST("List") {
  List<TestElement, &TestElement::link> list;
  KJ_EXPECT(list.empty());
  KJ_EXPECT(list.size() == 0);

  TestElement foo(123);
  TestElement bar(456);
  TestElement baz(789);

  {
    list.add(foo);
    KJ_DEFER(list.remove(foo));
    KJ_EXPECT(!list.empty());
    KJ_EXPECT(list.size() == 1);
    KJ_EXPECT(list.front().i == 123);

    {
      list.add(bar);
      KJ_EXPECT(list.size() == 2);
      KJ_DEFER(list.remove(bar));

      {
        auto iter = list.begin();
        KJ_ASSERT(iter != list.end());
        KJ_EXPECT(iter->i == 123);
        ++iter;
        KJ_ASSERT(iter != list.end());
        KJ_EXPECT(iter->i == 456);
        iter->i = 321;
        KJ_EXPECT(bar.i == 321);
        ++iter;
        KJ_ASSERT(iter == list.end());
      }

      const List<TestElement, &TestElement::link>& clist = list;

      {
        auto iter = clist.begin();
        KJ_ASSERT(iter != clist.end());
        KJ_EXPECT(iter->i == 123);
        ++iter;
        KJ_ASSERT(iter != clist.end());
        KJ_EXPECT(iter->i == 321);
        ++iter;
        KJ_ASSERT(iter == clist.end());
      }

      {
        list.addFront(baz);
        KJ_EXPECT(list.size() == 3);
        KJ_DEFER(list.remove(baz));

        {
          auto iter = list.begin();
          KJ_ASSERT(iter != list.end());
          KJ_EXPECT(iter->i == 789);
          ++iter;
          KJ_ASSERT(iter != list.end());
          KJ_EXPECT(iter->i == 123);
          ++iter;
          KJ_ASSERT(iter != list.end());
          KJ_EXPECT(iter->i == 321);
          ++iter;
          KJ_ASSERT(iter == list.end());
        }
      }
    }

    KJ_EXPECT(list.size() == 1);

    KJ_EXPECT(!list.empty());
    KJ_EXPECT(list.front().i == 123);

    {
      auto iter = list.begin();
      KJ_ASSERT(iter != list.end());
      KJ_EXPECT(iter->i == 123);
      ++iter;
      KJ_ASSERT(iter == list.end());
    }
  }

  KJ_EXPECT(list.empty());
  KJ_EXPECT(list.size() == 0);

  {
    list.addFront(bar);
    KJ_DEFER(list.remove(bar));
    KJ_EXPECT(!list.empty());
    KJ_EXPECT(list.size() == 1);
    KJ_EXPECT(list.front().i == 321);

    {
      auto iter = list.begin();
      KJ_ASSERT(iter != list.end());
      KJ_EXPECT(iter->i == 321);
      ++iter;
      KJ_ASSERT(iter == list.end());
    }

    {
      list.add(baz);
      KJ_EXPECT(list.size() == 2);
      KJ_DEFER(list.remove(baz));

      {
        auto iter = list.begin();
        KJ_ASSERT(iter != list.end());
        KJ_EXPECT(iter->i == 321);
        ++iter;
        KJ_ASSERT(iter != list.end());
        KJ_EXPECT(iter->i == 789);
        ++iter;
        KJ_ASSERT(iter == list.end());
      }
    }
  }

  KJ_EXPECT(list.empty());
  KJ_EXPECT(list.size() == 0);
}

KJ_TEST("List remove while iterating") {
  List<TestElement, &TestElement::link> list;
  KJ_EXPECT(list.empty());

  TestElement foo(123);
  list.add(foo);
  KJ_DEFER(list.remove(foo));

  TestElement bar(456);
  list.add(bar);

  TestElement baz(789);
  list.add(baz);
  KJ_DEFER(list.remove(baz));

  KJ_EXPECT(foo.link.isLinked());
  KJ_EXPECT(bar.link.isLinked());
  KJ_EXPECT(baz.link.isLinked());

  {
    auto iter = list.begin();
    KJ_ASSERT(iter != list.end());
    KJ_EXPECT(iter->i == 123);
    ++iter;

    KJ_ASSERT(iter != list.end());
    KJ_EXPECT(iter->i == 456);
    list.remove(*iter);
    ++iter;

    KJ_ASSERT(iter != list.end());
    KJ_EXPECT(iter->i == 789);
    ++iter;

    KJ_EXPECT(iter == list.end());
  }

  KJ_EXPECT(foo.link.isLinked());
  KJ_EXPECT(!bar.link.isLinked());
  KJ_EXPECT(baz.link.isLinked());

  {
    auto iter = list.begin();
    KJ_ASSERT(iter != list.end());
    KJ_EXPECT(iter->i == 123);
    ++iter;

    KJ_ASSERT(iter != list.end());
    KJ_EXPECT(iter->i == 789);
    ++iter;

    KJ_EXPECT(iter == list.end());
  }
}

KJ_TEST("List remove from wrong list leaves owning list intact") {
  List<TestElement, &TestElement::link> listA;
  List<TestElement, &TestElement::link> listB;
  List<TestElement, &TestElement::link> emptyList;

  TestElement foo(1);
  TestElement bar(2);
  TestElement baz(3);

  listA.add(foo);
  KJ_DEFER(if (foo.link.isLinked()) listA.remove(foo));
  listB.add(baz);
  KJ_DEFER(if (baz.link.isLinked()) listB.remove(baz));

  // Removing a sole element from an empty or non-empty wrong list throws without mutating listA.
  KJ_EXPECT_THROW_MESSAGE("different list", emptyList.remove(foo));
  KJ_EXPECT_THROW_MESSAGE("different list", listB.remove(foo));
  KJ_EXPECT(emptyList.empty());
  KJ_EXPECT(emptyList.size() == 0);
  KJ_EXPECT(!listA.empty());
  KJ_EXPECT(listA.size() == 1);
  KJ_EXPECT(&listA.front() == &foo);
  KJ_EXPECT(foo.link.isLinked());

  // Removing a non-tail element from an empty wrong list throws without underflowing emptyList or
  // detaching foo from listA.
  listA.add(bar);
  KJ_DEFER(if (bar.link.isLinked()) listA.remove(bar));
  KJ_EXPECT_THROW_MESSAGE("different list", emptyList.remove(foo));
  KJ_EXPECT(emptyList.empty());
  KJ_EXPECT(emptyList.size() == 0);
  KJ_EXPECT(listA.size() == 2);

  // Removing the tail of a multi-element list from a non-empty wrong list throws without detaching
  // bar from foo in listA.
  KJ_EXPECT_THROW_MESSAGE("different list", listB.remove(bar));
  KJ_EXPECT(listA.size() == 2);
  {
    auto iter = listA.begin();
    KJ_ASSERT(iter != listA.end());
    KJ_EXPECT(&*iter == &foo);
    ++iter;
    KJ_ASSERT(iter != listA.end());
    KJ_EXPECT(&*iter == &bar);
    ++iter;
    KJ_EXPECT(iter == listA.end());
  }

  // Subsequent removals from the true owning list still succeed cleanly.
  listA.remove(bar);
  listA.remove(foo);
  KJ_EXPECT(listA.empty());
  KJ_EXPECT(listA.size() == 0);
}

}  // namespace
}  // namespace kj
