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

#pragma once

#include "exception.capnp.h"
#include <kj/exception.h>

CAPNP_BEGIN_HEADER

namespace capnp {
// The generated type retains its original qualified name for RPC clients.
using Exception = rpc::Exception;
}  // namespace capnp

namespace kj {

void serializeException(const Exception& exception, capnp::Exception::Builder builder);
// Writes the description verbatim, keeping context and remote trace text separate. Use a
// freshly initialized builder. Process-specific local stack addresses are never serialized.
// Both functions retain at most the outermost 256 context frames rather than failing on depth.

Exception deserializeException(capnp::Exception::Reader reader);
// The result owns all decoded data. Unknown wire types are treated as FAILED.

}  // namespace kj

CAPNP_END_HEADER
