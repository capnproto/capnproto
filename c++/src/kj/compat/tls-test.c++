// Copyright (c) 2016 Sandstorm Development Group, Inc. and contributors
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

#if KJ_HAS_OPENSSL

#if _WIN32
#include <kj/win32-api-version.h>
#endif

#include "tls.h"

#include "http.h"

#include <openssl/opensslv.h>

#include <stdlib.h>

#if _WIN32
#include <winsock2.h>

#include <kj/windows-sanity.h>
#else
#include <sys/socket.h>
#endif

#include <kj/async-io.h>
#include <kj/test.h>

namespace kj {
namespace {

// =======================================================================================
// test data
//
// made with make-test-certs.sh
static constexpr char CA_CERT[] =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIGMzCCBBugAwIBAgIUPf0B2haYtUxIu2XIb3uKIxYVp8YwDQYJKoZIhvcNAQEL\n"
    "BQAwgacxCzAJBgNVBAYTAlVTMRMwEQYDVQQIDApDYWxpZm9ybmlhMRIwEAYDVQQH\n"
    "DAlQYWxvIEFsdG8xFTATBgNVBAoMDFNhbmRzdG9ybS5pbzEbMBkGA1UECwwSVGVz\n"
    "dGluZyBEZXBhcnRtZW50MRcwFQYDVQQDDA5jYS5leGFtcGxlLmNvbTEiMCAGCSqG\n"
    "SIb3DQEJARYTZ2FycGx5QHNhbmRzdG9ybS5pbzAgFw0yNjEyMDMyMjQyMzFaGA8y\n"
    "MTI2MTEwOTIyNDIzMVowgacxCzAJBgNVBAYTAlVTMRMwEQYDVQQIDApDYWxpZm9y\n"
    "bmlhMRIwEAYDVQQHDAlQYWxvIEFsdG8xFTATBgNVBAoMDFNhbmRzdG9ybS5pbzEb\n"
    "MBkGA1UECwwSVGVzdGluZyBEZXBhcnRtZW50MRcwFQYDVQQDDA5jYS5leGFtcGxl\n"
    "LmNvbTEiMCAGCSqGSIb3DQEJARYTZ2FycGx5QHNhbmRzdG9ybS5pbzCCAiIwDQYJ\n"
    "KoZIhvcNAQEBBQADggIPADCCAgoCggIBAKM7ehA1z8V7UFYQ79654kkBWB4UlhNs\n"
    "M66iPF6eV6NrOnGTJczRAK05ocJX77TvJYnxlZFSjFyew+l5N4kFkTg4DkesnDCJ\n"
    "/A1JYPq9sGhVy7sl8KaL4jU1XbhetTROndIng28Mg9vlhElAQj7qQPtNROsOK7pd\n"
    "HgI0YNN3AKAvHdHyWJywMGnuhfBptXOPyEpErDlEYaeMLt0HQu57Q+p42PVUPgFD\n"
    "keBro2qTdpXGjMnj9C/bbavzvY+QxhvY8xNW9aCzyGSI4BBgXlmMnmJgRP03cz2h\n"
    "kPo8zcgzdtzXUkY4Q19qmVm+LaiQQ0hrxt3zp8m+I9U1Huu1ymC/+DVEJyG0Nis0\n"
    "5cAjSkrgs7B03c+T8QUy4OAAQHVrSTyV7EUBeQeJ3XMmgaLEG+TjPB6zkublWYzY\n"
    "GwpXHxF4neA4Mz3z3dyAzqhUYCCCfFz2em7BlCsUex+kk9XNPI2J+SEtGKSAMeCx\n"
    "moM5bjXJ9Cu6R2bDvEfA/SblGjT5b7nwRaBLuuAXuTQHCtJAJ50VcEei/g85bUOr\n"
    "yoxbfYZE9xhdz09bbILs7hJZgpY6+NDFk7tge/6ymxjQLU5kLv8+5VraMuPaQSlL\n"
    "wkZS1p4ZnAO2G+/JjSW3GfR0AnMR3m95zUZY2yB2Aej79oxCFCUfDx7BPsCL9sbZ\n"
    "TbOzFmyriXL/AgMBAAGjUzBRMB0GA1UdDgQWBBRmhMaBmSZ7V5SA7lX10z/i6cCw\n"
    "zjAfBgNVHSMEGDAWgBRmhMaBmSZ7V5SA7lX10z/i6cCwzjAPBgNVHRMBAf8EBTAD\n"
    "AQH/MA0GCSqGSIb3DQEBCwUAA4ICAQA0U5Gfltuc8G96YYMYQ6QieVdKgbOJos9o\n"
    "gnp9vazRSmH+VwVJqnbl6f7EU5DA3tvCnDTi+uQiLTsBxoWPNdhJt4zUkzTmTOo/\n"
    "ZQyfWacJ6rtvsxn0pT2dWbKuVla4wtH//KfO2m5BMoMiS7upCZTpFjm3aklGtiEf\n"
    "CmXlqtQ3aRi+jlCRuSZGB0qARay8DPs0ZTtIHca5YG/gx6RD7cPOLvFrEN3Dw+eJ\n"
    "t9HmuRRxANycS29fGo0njAJJbMuwe+UuvQ3yEmHJECXPAfjONfFes1coBtVhQYpe\n"
    "2e9iPPYPUwcnO/t2erMxX6sBDk1zVkA+2p+/OuIjzLZLFryc4ESto0OtC0FCQAxl\n"
    "NBlKVlKXGdNBb5RMwJJKSbmnMmoHRldE7loeHZxXYcQzp4qqYQCRsFDmStyJu+Ir\n"
    "TyWug8rNHTnzwKxh7a+MD1P0hpAfpGiPTQQjfsg5YyOkG3Sjq/G+rtOE/qce48HP\n"
    "N/3pxAqljE47WeiJ1Uq94v1r8UwFxF+q9ujjwkJVKcoMhbSwZuovLxrwasey2Gfc\n"
    "1PQDTekOiWv0oCQKbU1gXI4QBtH+KOiRcs66gD9+1ctaqeBDCeGLOXDLLkcojC2n\n"
    "AcMJuZpZdkfE/hohqkWdbEHukTxwCV5/MQzjp1GQqfqVEK9lvR+gkOzfoiiS++9G\n"
    "8vcHSCuvew==\n"
    "-----END CERTIFICATE-----\n";

static constexpr char INTERMEDIATE_CERT[] =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIGETCCA/mgAwIBAgICEAAwDQYJKoZIhvcNAQELBQAwgacxCzAJBgNVBAYTAlVT\n"
    "MRMwEQYDVQQIDApDYWxpZm9ybmlhMRIwEAYDVQQHDAlQYWxvIEFsdG8xFTATBgNV\n"
    "BAoMDFNhbmRzdG9ybS5pbzEbMBkGA1UECwwSVGVzdGluZyBEZXBhcnRtZW50MRcw\n"
    "FQYDVQQDDA5jYS5leGFtcGxlLmNvbTEiMCAGCSqGSIb3DQEJARYTZ2FycGx5QHNh\n"
    "bmRzdG9ybS5pbzAgFw0yNjEyMDMyMjQyMzFaGA8yMTI2MTEwOTIyNDIzMVowgZcx\n"
    "CzAJBgNVBAYTAlVTMRMwEQYDVQQIDApDYWxpZm9ybmlhMRUwEwYDVQQKDAxTYW5k\n"
    "c3Rvcm0uaW8xGzAZBgNVBAsMElRlc3RpbmcgRGVwYXJ0bWVudDEbMBkGA1UEAwwS\n"
    "aW50LWNhLmV4YW1wbGUuY29tMSIwIAYJKoZIhvcNAQkBFhNnYXJwbHlAc2FuZHN0\n"
    "b3JtLmlvMIICIjANBgkqhkiG9w0BAQEFAAOCAg8AMIICCgKCAgEApLIyVcZucucz\n"
    "J9IhD5B9R71aJV+POrTC0xCDVvDQ8AmWZXnjDGaAvn89CmWcHhq3bnOJlppOS2+r\n"
    "BDhY5b2PuvdyyTpI1iIZGTDBqcZGuMvkSCWeK9veS9BZ8vAEJds+OcLxpNRLX1Jl\n"
    "6954Aydgfb/6Rv7iOwGrdOrExhE7GknFkmY259UKTzCD2m7KJJ5xhCWgiLVY2ULe\n"
    "74iZuv22juFtTI4Zyz/JfJANHX2A3qCHPwnMMP0JRXHJBZJetQRHfHqLJLGw9UdF\n"
    "pcvs6W72yzMrRjlyCEtExeAhCH9MAnGhINvI3wyMvV0BJIQ6o7UFQamOTG9S4+E9\n"
    "yeqt+xjDUms5VD1bhHtm0BitGCQURkuNUI3AaUV0FB7tB9KPPrGy6KrKwTTPvsm+\n"
    "mXgNXGcXmJF8YUkYyR76cbVekYeaKLOTtxV6QX4xB5S/8L4zbJ4Z/lsERZ5cwJRw\n"
    "oKC5oII5rP0DCgLxYxM9oL9PmZnM+ZqxdRb7FWS01DydVd/a0zx7prC5UO8+eFaB\n"
    "3TeG9oQQPz++hgw0nezy0yFu/zKr59a5kJ+QkpPgWKGMFoYWI16o9YX5fMUA+xnC\n"
    "VbDYUa83BWkMpn8xAlFGA1+Xul4UTxHwvn0Fiaf9d7x/jUF0U+JrczK8Awl0W3hA\n"
    "cPBUC4izb6T0BdMgr+0Fjbf80P/WtBsCAwEAAaNTMFEwHQYDVR0OBBYEFBL/okLT\n"
    "U50LLvDNNA9wykJ+1KfIMB8GA1UdIwQYMBaAFGaExoGZJntXlIDuVfXTP+LpwLDO\n"
    "MA8GA1UdEwEB/wQFMAMBAf8wDQYJKoZIhvcNAQELBQADggIBADP6XzxszJo5fwHt\n"
    "xLY8SBMJ+DPJNmYDjIHcDrGlA/I0W8ifxdzTpbDUohCRVFbND8c3tuR62FrDnAT1\n"
    "20qupg36iV3An8Zp62SI8TKKsFxtnsOLp4USkBX6qfJn5iN6f1TaIKU4m07Ipztj\n"
    "7BbIPexp46St6D+4kbk4FiesYbcsuF6lBoToB06JIBMWFcF5yfjQjXbcAIOXputP\n"
    "bwpdjZdG9rljRQAB04EvYeMM8ocmIvS5Wfxkn5d413CYQmat92G01RhpDBXHk61S\n"
    "LDkGQLnhs2+y0Hy0UGwZ43eGvlBsBWmIh3P5MPN/oFCd58xjvLq/V9MdSWg2pVul\n"
    "GbM+TsKLrWYHmT0KgpISkgjebsDkkC67BUbtVUxYJjvVgWnyM7kLJBli93IIOhra\n"
    "U/3Hxslh4hnJpCvXndS3GPW46ckRB4/0pS/j+q1J65s3/5dAhJQ09PULhfADkt1j\n"
    "AjOGh81ow6xpgBpY1q+OyPY2VSwNAGbrOxADHF8v75hqjJOFdn627clPzL8bIJH/\n"
    "nBlGY/Vv5+5CXcFT01HRzpIjibEGHluY9bqMOElbsXkC8VeFiU+6SqjmF1CEu8mN\n"
    "noOLhfDf7L3w2z/HHd5F/nxWjz7KHILL62xq7p57Qa1Swy+e817Rfg13Y42D3NO/\n"
    "P9v605IqLBBMWuhq/4zajTKckBI1\n"
    "-----END CERTIFICATE-----\n";

static constexpr char HOST_KEY[] =
    "-----BEGIN PRIVATE KEY-----\n"
    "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\n"
    "vI0wRtKsujmF3WyC/xpQxKxiO4r86TI=\n"
    "-----END PRIVATE KEY-----\n";

static constexpr char VALID_CERT[] =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIGDDCCA/SgAwIBAgICEAAwDQYJKoZIhvcNAQELBQAwgZcxCzAJBgNVBAYTAlVT\n"
    "MRMwEQYDVQQIDApDYWxpZm9ybmlhMRUwEwYDVQQKDAxTYW5kc3Rvcm0uaW8xGzAZ\n"
    "BgNVBAsMElRlc3RpbmcgRGVwYXJ0bWVudDEbMBkGA1UEAwwSaW50LWNhLmV4YW1w\n"
    "bGUuY29tMSIwIAYJKoZIhvcNAQkBFhNnYXJwbHlAc2FuZHN0b3JtLmlvMCAXDTI2\n"
    "MTIwMzIyNDIzMloYDzIxMjYxMjAzMjI0MjMyWjCBkDELMAkGA1UEBhMCVVMxEzAR\n"
    "BgNVBAgMCkNhbGlmb3JuaWExFTATBgNVBAoMDFNhbmRzdG9ybS5pbzEbMBkGA1UE\n"
    "CwwSVGVzdGluZyBEZXBhcnRtZW50MRQwEgYDVQQDDAtleGFtcGxlLmNvbTEiMCAG\n"
    "CSqGSIb3DQEJARYTZ2FycGx5QHNhbmRzdG9ybS5pbzCCAiIwDQYJKoZIhvcNAQEB\n"
    "BQADggIPADCCAgoCggIBAOSJ86JfXJJxCauaZQTe4NDCv1Y38OJftsql4qcQvHor\n"
    "bVrVz2wyYNmLb7GrGkHHc6yWQGwwbYuaOx6wDMBkRPTBIRe75rqGa+MyeHrvR6t/\n"
    "yyJCxHCuPFAKBXVB/tt0xWRJNF14oiaVRG3rZUHQDEWawSgs5Eku4ftYVIvZ2EO/\n"
    "tvpTgbzvEUd36RPENO8Zm9zR0EwpW5LCRflTE1bEO0RCjDawxnlqrbcGU2oDJ3Fb\n"
    "nOV5PemjlZVOzx/QtMpoaiY3lsLWWSK3F483O9P0LNIFB5VPMNchs2grZY8GQxhI\n"
    "OX5a+LVzTpX4UJGubh7EAB+WjwCuS35NWuTcNwfHeJKS7Ri7ReWKsNZTduIJXy0E\n"
    "wtEUJZe6Xr0dNdo+bu+JYiV77RsRz8ELnvwaodQbtA0ZrLuEHTUefHZhvfuBbhHN\n"
    "uMaFQL9mnZJ0DfpOKQ33x9orD0RXsNM8kQbqgTYVOIwirwaBVqokUv0Au2XsR7dz\n"
    "5W/ODYskMwzLg3kAev8nrY9kgaAjbSYFoUbjFOTKUeSUNYJ6v98VPD7KIY0/SjTQ\n"
    "qRAJ1Cgx0shlrBpbMFysXyVJ06CNiagEow1hI/sOrV/SPAn7yosrDD5a+zyXxf1a\n"
    "cQWxinDs9clnqW1vCe6GZtLRWVIOw1Jxqw0O4OsuWzbWKbv4pfSMwEq0UL4Dm5Aj\n"
    "AgMBAAGjZTBjMAkGA1UdEwQCMAAwFgYDVR0RBA8wDYILZXhhbXBsZS5jb20wHQYD\n"
    "VR0OBBYEFBU1wcfP/l6nHO2fFgsyagKGz9zVMB8GA1UdIwQYMBaAFBL/okLTU50L\n"
    "LvDNNA9wykJ+1KfIMA0GCSqGSIb3DQEBCwUAA4ICAQBTgUt9B4v/o2g3QIgg1Hxt\n"
    "3AnZmAjTGKm0SHzp3qCyUWYoFKy6jCeXrDAKyFz2oab/LzWX+U7pDks1op5rSvEv\n"
    "FOluEcxe0qlVjt2u2wY+deoAaHfjepYbcqzKc4iTD6yyImJ210+etmT3AHPqrkZq\n"
    "c/f5yoel+V80ojpupboWxqB46G1ZFf49Jk6fNoWbtpOhLAleCasFFFEbaDxfg3LB\n"
    "gcWFF7lfC9IPFVYQGudTY4t2z2DDNoUZlnzcoePnTJSd0JkxKaPpqbyBSDnTvhu6\n"
    "xUXWUa7o8Bg3HaNFwJ12UMQIASA9viT26XtmDqV0IJSP+DzDUjI218PdWN86o6Wa\n"
    "/PkN+nZYLiKNwoTdm5MHtlVLUIGWwtiXZjGgFuJN0W4C7rDVhvNV0h7ltHLLb1uT\n"
    "I7vnAFHw85lplJ39yGSLY52PYdrWT4FD8TVUTAXEMJIb3RgEV7NqpzKxmCOS1/Ti\n"
    "vdQNToi49u/8hf5BexCX1i9O0bHFMKjg3mgjr0GAEhiGoDshJMKef6QYOqWxE1LH\n"
    "Vx76sGcVtjj8mvJolZLe/+jGql7EsMcjHg3olfRLfH2njTkE46iLgPFupU24pbk4\n"
    "GyNF/yp1oli7vSvKxDCybV6sEs8op4c2qAISeBsI0p/9nIyfCtLWRqEe/4p3qFe9\n"
    "VtimIO5W9TWOVO4W4D+new==\n"
    "-----END CERTIFICATE-----\n";

static constexpr char HOST_KEY2[] =
    "-----BEGIN PRIVATE KEY-----\n"
    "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\n"
    "0HJOn17hH6rB4dbwnXC5EzhRst1oLqY=\n"
    "-----END PRIVATE KEY-----\n";

static constexpr char VALID_CERT2[] =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIGDDCCA/SgAwIBAgICEAAwDQYJKoZIhvcNAQELBQAwgZcxCzAJBgNVBAYTAlVT\n"
    "MRMwEQYDVQQIDApDYWxpZm9ybmlhMRUwEwYDVQQKDAxTYW5kc3Rvcm0uaW8xGzAZ\n"
    "BgNVBAsMElRlc3RpbmcgRGVwYXJ0bWVudDEbMBkGA1UEAwwSaW50LWNhLmV4YW1w\n"
    "bGUuY29tMSIwIAYJKoZIhvcNAQkBFhNnYXJwbHlAc2FuZHN0b3JtLmlvMCAXDTI2\n"
    "MTIwMzIyNDIzMloYDzIxMjYxMjAzMjI0MjMyWjCBkDELMAkGA1UEBhMCVVMxEzAR\n"
    "BgNVBAgMCkNhbGlmb3JuaWExFTATBgNVBAoMDFNhbmRzdG9ybS5pbzEbMBkGA1UE\n"
    "CwwSVGVzdGluZyBEZXBhcnRtZW50MRQwEgYDVQQDDAtleGFtcGxlLm5ldDEiMCAG\n"
    "CSqGSIb3DQEJARYTZ2FycGx5QHNhbmRzdG9ybS5pbzCCAiIwDQYJKoZIhvcNAQEB\n"
    "BQADggIPADCCAgoCggIBAKo99Wet36G1XX/VSTznDTZ/U7g6nU8C/RszWnmvLxSI\n"
    "DKSrOOjK6uN3qwWGj9vXBNK3SlJg1B1QdaimtQUiYpkBpMR0hu9f+VbLk3Zmer/5\n"
    "AgkfBChg+KOYuI4wGv+HOW9vS7ac7rxuH30JFNRDDOf2KnOPKj4NtvtSCTYP06oz\n"
    "2RjGVjhvrQsnXCt07MW4+KKxmxUEgFN3Hw+6o9yc/wDOhnwfpVD8PGwNMq/LPdch\n"
    "bFbvWHKxLgLBRMsTgXJSYvCtrM3V7NBu4xE/KwBkaU7pUeG/AkZoZVU+klLc0R3M\n"
    "by9zQBDp7ATY6j6oiV/21nc+ozfY5eu8FlWUkap9pERQazM7JZTU0+pQTk3XeoNn\n"
    "TyuEvAkD2l19ABlCrdkimGLWfRtOtN0WCA2OWbRCXlSMxT5jCPq9Dz2Eo7f/wxRz\n"
    "hrhLj7EcPVnGs7AZZE+PCj+VKNc0BDvE47OH5Bm+3nlp02xXlDhT58t92DzD9SEo\n"
    "WlgpCEnXW2C19ZKUB6rw5thJGZfcI/+3dmc5czZqodk2CPEJAv7JpGyJOfgXaxar\n"
    "+0jZN77BufR2PSHoQyGg0VLRvLLB0T26crKUe7ZdhDXoSIL2mDjTX1jh4Sw+MblZ\n"
    "5uhgSq/+cQkavAV6kuV860zU0zR5FrwnqUMWry3w6R1XGh3QpDq+g1ePIjeu0hTv\n"
    "AgMBAAGjZTBjMAkGA1UdEwQCMAAwFgYDVR0RBA8wDYILZXhhbXBsZS5uZXQwHQYD\n"
    "VR0OBBYEFE2pcbaFiN9IkE4JOlQKrBHSRjtWMB8GA1UdIwQYMBaAFBL/okLTU50L\n"
    "LvDNNA9wykJ+1KfIMA0GCSqGSIb3DQEBCwUAA4ICAQAXLL8y3RvSRisRPSl7VJPO\n"
    "jKbL9sBi3IzBTxeVRgfiWFSCRZ1wN49LUJt7IS7GmzYbvGt25UpRBoLYQsZmCD6R\n"
    "CYzxX70QlVUHPg5a4iVUU2JsAAU8gnd1/goFjZUIjM0zuBAwEDFYgH7gQ81c2Uu5\n"
    "nXmTzw56iv9ag5ZEtWIQnEUMJ+//V7VZNCfqGwGUcoLYZSQEop1LhHbqZanQoYgA\n"
    "HjraXh73ubN5sPqtVjJrIEEokg5LnsvwDlYwXqjI1621JykDYusWCtA65RIcYUvl\n"
    "1aMLg/Ksij5Od9ndH3nkUdxTQN663S5eqFF3CB8BfsN19bYwmCF9N21ZOacEa6ao\n"
    "5meF7vfxQ71td0ajRsc+oROjONySOJK5n/pqmuBSgfEKF/0oMTqrte9qrbIrvP9F\n"
    "90yXlfY+LMU1kuynuvOCUHyDtDNP9oUrSETZEmOCLuaPEP2hX/kLaVl5q2q4XJtb\n"
    "6rusbsewbswEnVbRnWPehWGyQ2O6ijiJQXAyoGXuzDzLwcVlzxbIC1CPT9ZJ5YtN\n"
    "FA3es2BSAJnFYZbjQ8IE7DOHRybrYSAhFbj/cwSH45jbEB/X1MVL866rgibvKL3w\n"
    "CnsWZrjZiFwe3oEuO7P4gOYc+O15jY/dNTo+ajejd6mkxZnPMqPBHO/ME9ku23px\n"
    "TkXm/Exq10YNa/+n5mmqug==\n"
    "-----END CERTIFICATE-----\n";

static constexpr char EXPIRED_CERT[] =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIGCjCCA/KgAwIBAgICEAAwDQYJKoZIhvcNAQELBQAwgZcxCzAJBgNVBAYTAlVT\n"
    "MRMwEQYDVQQIDApDYWxpZm9ybmlhMRUwEwYDVQQKDAxTYW5kc3Rvcm0uaW8xGzAZ\n"
    "BgNVBAsMElRlc3RpbmcgRGVwYXJ0bWVudDEbMBkGA1UEAwwSaW50LWNhLmV4YW1w\n"
    "bGUuY29tMSIwIAYJKoZIhvcNAQkBFhNnYXJwbHlAc2FuZHN0b3JtLmlvMB4XDTE2\n"
    "MDEwMTAwMDAwMFoXDTE2MDEwMTAwMDAwMFowgZAxCzAJBgNVBAYTAlVTMRMwEQYD\n"
    "VQQIDApDYWxpZm9ybmlhMRUwEwYDVQQKDAxTYW5kc3Rvcm0uaW8xGzAZBgNVBAsM\n"
    "ElRlc3RpbmcgRGVwYXJ0bWVudDEUMBIGA1UEAwwLZXhhbXBsZS5jb20xIjAgBgkq\n"
    "hkiG9w0BCQEWE2dhcnBseUBzYW5kc3Rvcm0uaW8wggIiMA0GCSqGSIb3DQEBAQUA\n"
    "A4ICDwAwggIKAoICAQDkifOiX1yScQmrmmUE3uDQwr9WN/DiX7bKpeKnELx6K21a\n"
    "1c9sMmDZi2+xqxpBx3OslkBsMG2LmjsesAzAZET0wSEXu+a6hmvjMnh670erf8si\n"
    "QsRwrjxQCgV1Qf7bdMVkSTRdeKImlURt62VB0AxFmsEoLORJLuH7WFSL2dhDv7b6\n"
    "U4G87xFHd+kTxDTvGZvc0dBMKVuSwkX5UxNWxDtEQow2sMZ5aq23BlNqAydxW5zl\n"
    "eT3po5WVTs8f0LTKaGomN5bC1lkitxePNzvT9CzSBQeVTzDXIbNoK2WPBkMYSDl+\n"
    "Wvi1c06V+FCRrm4exAAflo8Arkt+TVrk3DcHx3iSku0Yu0XlirDWU3biCV8tBMLR\n"
    "FCWXul69HTXaPm7viWIle+0bEc/BC578GqHUG7QNGay7hB01Hnx2Yb37gW4RzbjG\n"
    "hUC/Zp2SdA36TikN98faKw9EV7DTPJEG6oE2FTiMIq8GgVaqJFL9ALtl7Ee3c+Vv\n"
    "zg2LJDMMy4N5AHr/J62PZIGgI20mBaFG4xTkylHklDWCer/fFTw+yiGNP0o00KkQ\n"
    "CdQoMdLIZawaWzBcrF8lSdOgjYmoBKMNYSP7Dq1f0jwJ+8qLKww+Wvs8l8X9WnEF\n"
    "sYpw7PXJZ6ltbwnuhmbS0VlSDsNScasNDuDrLls21im7+KX0jMBKtFC+A5uQIwID\n"
    "AQABo2UwYzAJBgNVHRMEAjAAMBYGA1UdEQQPMA2CC2V4YW1wbGUuY29tMB0GA1Ud\n"
    "DgQWBBQVNcHHz/5epxztnxYLMmoChs/c1TAfBgNVHSMEGDAWgBQS/6JC01OdCy7w\n"
    "zTQPcMpCftSnyDANBgkqhkiG9w0BAQsFAAOCAgEAXhAkrlZuGkBKpYYUK8KRVRLw\n"
    "GZp4iErWK+4up1s/iRNORhIepfp2bdqONEbDDbYrdPjvQuciTyACInT+7+NO9ZyJ\n"
    "LRiiLI1udDlOo6iE49N6cobdiGIWwDRKKmWAoXSZ+YJmE47mmIcevbBnPS4j0rUR\n"
    "I6KR8HtaAdM4kpqiRL9v3R2tA37hSj6OgGHunU8eQA6LKyIzp/0QIo8H3XQuQZB8\n"
    "dPQKyaWg/sjkP1AOtdUsTn9TowOXyPCrZ7Q5WYfyafuSQQXQhB3b+/Lfg3XYvvxh\n"
    "pMSqZ2g6JqOIqt3ysBruNBkkjtHtqMjIa4rdciPGID9TtUvuM00OqCsZ2IjSZGOr\n"
    "my1RH3BnKQDfLFttkFtPfPSf1vQVPxYxcvkBuPAJKLyXaG9QOik78a8oOr1C/3h3\n"
    "Zwd4ayYHJpmkQRHK43ZPhUvoERgWr2QEUqXzPMWBOrw+C3T1WHN2gAgEsjktI2PC\n"
    "dItk0OL8/ejTq5c+h+ZtA2cgtMHroMEJK4S1ZegC0ZOcpAoT7a8eQjz2Y5H1OKbT\n"
    "4ekB5L88WIYGCLWtO/xJZbuvAExqDL1qNWf7Lnu4grdICmjSey/VjFKM4brxlgSm\n"
    "Rda2hO7PsOXKqf+GDO1eVUWqF0QQWSdHvf6GLT66e33/EPWAnKo/ts4MDvW0xbzB\n"
    "KHT7jsiyIA7X+02t4ik=\n"
    "-----END CERTIFICATE-----\n";

static constexpr char SELF_SIGNED_CERT[] =
    "-----BEGIN CERTIFICATE-----\n"
    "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\n"
    "W8VeuQzpEITSXbynD8KSnPwqWSl9B9+CLA==\n"
    "-----END CERTIFICATE-----\n";

// =======================================================================================

class ErrorNexus {
  // Helper class that wraps various promises such that if one throws an exception, they all do.

public:
  ErrorNexus(): ErrorNexus(kj::newPromiseAndFulfiller<void>()) {}

  template <typename T>
  kj::Promise<T> wrap(kj::Promise<T>&& promise) {
    return promise.catch_([this](kj::Exception&& e) -> kj::Promise<T> {
      fulfiller->reject(kj::cp(e));
      return kj::mv(e);
    }).exclusiveJoin(failurePromise.addBranch().then([]() -> T { KJ_UNREACHABLE; }));
  }

private:
  kj::ForkedPromise<void> failurePromise;
  kj::Own<kj::PromiseFulfiller<void>> fulfiller;

  ErrorNexus(kj::PromiseFulfillerPair<void> paf)
      : failurePromise(kj::mv(paf.promise).fork()),
        fulfiller(kj::mv(paf.fulfiller)) {}
};

struct TlsTest {
  kj::AsyncIoContext io = setupAsyncIo();
  TlsContext tlsClient;
  TlsContext tlsServer;

  TlsTest(TlsContext::Options clientOpts = defaultClient(),
          TlsContext::Options serverOpts = defaultServer())
      : tlsClient(kj::mv(clientOpts)),
        tlsServer(kj::mv(serverOpts)) {}

  static TlsContext::Options defaultServer() {
    static TlsKeypair keypair = {
      TlsPrivateKey(HOST_KEY),
      TlsCertificate(kj::str(VALID_CERT, INTERMEDIATE_CERT))
    };
    TlsContext::Options options;
    options.defaultKeypair = keypair;
    return options;
  }

  static TlsContext::Options defaultClient() {
    static TlsCertificate caCert(CA_CERT);
    TlsContext::Options options;
    options.useSystemTrustStore = false;
    options.trustedCertificates = kj::arrayPtr(&caCert, 1);
    return options;
  }

  Promise<void> writeToServer(AsyncIoStream& client) {
    return client.write("foo", 4);
  }

  Promise<void> readFromClient(AsyncIoStream& server) {
    auto buf = heapArray<char>(4);

    auto readPromise = server.read(buf.begin(), buf.size());

    auto checkBuffer = [buf = kj::mv(buf)]() {
      KJ_ASSERT(kj::StringPtr(buf.begin(), buf.end()-1) == kj::StringPtr("foo"));
    };

    return readPromise.then(kj::mv(checkBuffer));
  }

  void testConnection(AsyncIoStream& client, AsyncIoStream& server) {
    auto writePromise = writeToServer(client);
    auto readPromise = readFromClient(server);

    writePromise.wait(io.waitScope);
    readPromise.wait(io.waitScope);
  };
};

KJ_TEST("TLS basics") {
  TlsTest test;
  ErrorNexus e;

  auto pipe = test.io.provider->newTwoWayPipe();

  auto clientPromise = e.wrap(test.tlsClient.wrapClient(kj::mv(pipe.ends[0]), "example.com"));
  auto serverPromise = e.wrap(test.tlsServer.wrapServer(kj::mv(pipe.ends[1])));

  auto client = clientPromise.wait(test.io.waitScope);
  auto server = serverPromise.wait(test.io.waitScope);

  test.testConnection(*client, *server);

  // Test clean shutdown.
  {
    auto eofPromise = server->readAllText();
    KJ_EXPECT(!eofPromise.poll(test.io.waitScope));
    client->shutdownWrite();
    KJ_ASSERT(eofPromise.poll(test.io.waitScope));
    KJ_EXPECT(eofPromise.wait(test.io.waitScope) == ""_kj);
  }

  // Test UNCLEAN shutdown in other direction.
  {
    auto eofPromise = client->readAllText();
    KJ_EXPECT(!eofPromise.poll(test.io.waitScope));
    { auto drop = kj::mv(server); }
    KJ_EXPECT(eofPromise.poll(test.io.waitScope));
    KJ_EXPECT_THROW(DISCONNECTED, eofPromise.wait(test.io.waitScope));
  }
}

KJ_TEST("TLS half-duplex") {
  // Test shutting down one direction of a connection but continuing to stream in the other
  // direction.

  TlsTest test;
  ErrorNexus e;

  auto pipe = test.io.provider->newTwoWayPipe();

  auto clientPromise = e.wrap(test.tlsClient.wrapClient(kj::mv(pipe.ends[0]), "example.com"));
  auto serverPromise = e.wrap(test.tlsServer.wrapServer(kj::mv(pipe.ends[1])));

  auto client = clientPromise.wait(test.io.waitScope);
  auto server = serverPromise.wait(test.io.waitScope);

  client->shutdownWrite();
  KJ_EXPECT(server->readAllText().wait(test.io.waitScope) == "");

  for (uint i = 0; i < 100; i++) {
    char buffer[7];
    auto writePromise = server->write("foobar", 6);
    auto readPromise = client->read(buffer, 6);
    writePromise.wait(test.io.waitScope);
    readPromise.wait(test.io.waitScope);
    buffer[6] = '\0';
    KJ_ASSERT(kj::StringPtr(buffer, 6) == "foobar");
  }

  server->shutdownWrite();
  KJ_EXPECT(client->readAllText().wait(test.io.waitScope) == "");
}

KJ_TEST("TLS peer identity") {
  TlsTest test;
  ErrorNexus e;

  auto pipe = test.io.provider->newTwoWayPipe();

  auto innerClientId = kj::LocalPeerIdentity::newInstance({});
  auto& innerClientIdRef = *innerClientId;
  auto clientPromise = e.wrap(test.tlsClient.wrapClient(
      kj::AuthenticatedStream { kj::mv(pipe.ends[0]), kj::mv(innerClientId) },
      "example.com"));

  auto innerServerId = kj::LocalPeerIdentity::newInstance({});
  auto& innerServerIdRef = *innerServerId;
  auto serverPromise = e.wrap(test.tlsServer.wrapServer(
    kj::AuthenticatedStream { kj::mv(pipe.ends[1]), kj::mv(innerServerId) }));

  auto client = clientPromise.wait(test.io.waitScope);
  auto server = serverPromise.wait(test.io.waitScope);

  {
    auto id = client.peerIdentity.downcast<TlsPeerIdentity>();
    KJ_ASSERT(id->hasCertificate());
    KJ_EXPECT(id->getCommonName() == "example.com");
    KJ_EXPECT(&id->getNetworkIdentity() == &innerClientIdRef);
    KJ_EXPECT(id->toString() == "example.com");
  }

  {
    auto id = server.peerIdentity.downcast<TlsPeerIdentity>();
    KJ_EXPECT(!id->hasCertificate());
    KJ_EXPECT_THROW_RECOVERABLE_MESSAGE(
        "client did not provide a certificate", id->getCommonName());
    KJ_EXPECT(&id->getNetworkIdentity() == &innerServerIdRef);
    KJ_EXPECT(id->toString() == "(anonymous client)");
  }

  test.testConnection(*client.stream, *server.stream);
}

KJ_TEST("TLS multiple messages") {
  TlsTest test;
  ErrorNexus e;

  auto pipe = test.io.provider->newTwoWayPipe();

  auto clientPromise = e.wrap(test.tlsClient.wrapClient(kj::mv(pipe.ends[0]), "example.com"));
  auto serverPromise = e.wrap(test.tlsServer.wrapServer(kj::mv(pipe.ends[1])));

  auto client = clientPromise.wait(test.io.waitScope);
  auto server = serverPromise.wait(test.io.waitScope);

  auto writePromise = client->write("foo", 3)
      .then([&]() { return client->write("bar", 3); });

  char buf[4];
  buf[3] = '\0';

  server->read(&buf, 3).wait(test.io.waitScope);
  KJ_ASSERT(kj::StringPtr(buf) == "foo");

  writePromise = writePromise
      .then([&]() { return client->write("baz", 3); });

  server->read(&buf, 3).wait(test.io.waitScope);
  KJ_ASSERT(kj::StringPtr(buf) == "bar");

  server->read(&buf, 3).wait(test.io.waitScope);
  KJ_ASSERT(kj::StringPtr(buf) == "baz");

  auto readPromise = server->read(&buf, 3);
  KJ_EXPECT(!readPromise.poll(test.io.waitScope));

  writePromise = writePromise
      .then([&]() { return client->write("qux", 3); });

  readPromise.wait(test.io.waitScope);
  KJ_ASSERT(kj::StringPtr(buf) == "qux");
}

KJ_TEST("TLS zero-sized write") {
  TlsTest test;
  ErrorNexus e;

  auto pipe = test.io.provider->newTwoWayPipe();

  auto clientPromise = e.wrap(test.tlsClient.wrapClient(kj::mv(pipe.ends[0]), "example.com"));
  auto serverPromise = e.wrap(test.tlsServer.wrapServer(kj::mv(pipe.ends[1])));

  auto client = clientPromise.wait(test.io.waitScope);
  auto server = serverPromise.wait(test.io.waitScope);

  char buf[7];
  auto readPromise = server->read(&buf, 6);

  client->write("", 0).wait(test.io.waitScope);
  client->write("foo", 3).wait(test.io.waitScope);
  client->write("", 0).wait(test.io.waitScope);
  client->write("bar", 3).wait(test.io.waitScope);

  readPromise.wait(test.io.waitScope);
  buf[6] = '\0';

  KJ_ASSERT(kj::StringPtr(buf) == "foobar");
}

kj::Promise<void> writeN(kj::AsyncIoStream& stream, kj::StringPtr text, size_t count) {
  if (count == 0) return kj::READY_NOW;
  --count;
  return stream.write(text.begin(), text.size())
      .then([&stream, text, count]() {
    return writeN(stream, text, count);
  });
}

kj::Promise<void> readN(kj::AsyncIoStream& stream, kj::StringPtr text, size_t count) {
  if (count == 0) return kj::READY_NOW;
  --count;
  auto buf = kj::heapString(text.size());
  auto promise = stream.read(buf.begin(), buf.size());
  return promise.then([&stream, text, buf=kj::mv(buf), count]() {
    KJ_ASSERT(buf == text, buf, text, count);
    return readN(stream, text, count);
  });
}

KJ_TEST("TLS full duplex") {
  TlsTest test;
  ErrorNexus e;

  auto pipe = test.io.provider->newTwoWayPipe();

#if _WIN32
  // On Windows we observe that `writeUp`, below, completes before the other end has started
  // reading, failing the `!writeUp.poll()` expectation. I guess Windows has big buffers. We can
  // fix this by requesting small buffers here. (Worth keeping in mind that Windows doesn't have
  // socketpairs, so `newTwoWayPipe()` is implemented in terms of loopback TCP, ugh.)
  uint small = 256;
  pipe.ends[0]->setsockopt(SOL_SOCKET, SO_SNDBUF, &small, sizeof(small));
  pipe.ends[0]->setsockopt(SOL_SOCKET, SO_RCVBUF, &small, sizeof(small));
#endif

  auto clientPromise = e.wrap(test.tlsClient.wrapClient(kj::mv(pipe.ends[0]), "example.com"));
  auto serverPromise = e.wrap(test.tlsServer.wrapServer(kj::mv(pipe.ends[1])));

  auto client = clientPromise.wait(test.io.waitScope);
  auto server = serverPromise.wait(test.io.waitScope);

  auto writeUp = writeN(*client, "foo", 10000);
  auto readDown = readN(*client, "bar", 10000);
#if !(_WIN32 && __clang__)
  // TODO(someday): work out why this expectation fails even with the above fix
  KJ_EXPECT(!writeUp.poll(test.io.waitScope));
#endif
  KJ_EXPECT(!readDown.poll(test.io.waitScope));

  auto writeDown = writeN(*server, "bar", 10000);
  auto readUp = readN(*server, "foo", 10000);

  readUp.wait(test.io.waitScope);
  readDown.wait(test.io.waitScope);
  writeUp.wait(test.io.waitScope);
  writeDown.wait(test.io.waitScope);
}

class TestSniCallback: public TlsSniCallback {
public:
  kj::Maybe<TlsKeypair> getKey(kj::StringPtr hostname) override {
    ++callCount;

    KJ_ASSERT(hostname == "example.com");
    return TlsKeypair {
      TlsPrivateKey(HOST_KEY),
      TlsCertificate(kj::str(VALID_CERT, INTERMEDIATE_CERT))
    };
  }

  uint callCount = 0;
};

KJ_TEST("TLS SNI") {
  TlsContext::Options serverOptions;
  TestSniCallback callback;
  serverOptions.sniCallback = callback;

  TlsTest test(TlsTest::defaultClient(), kj::mv(serverOptions));
  ErrorNexus e;

  auto pipe = test.io.provider->newTwoWayPipe();

  auto clientPromise = e.wrap(test.tlsClient.wrapClient(kj::mv(pipe.ends[0]), "example.com"));
  auto serverPromise = e.wrap(test.tlsServer.wrapServer(kj::mv(pipe.ends[1])));

  auto client = clientPromise.wait(test.io.waitScope);
  auto server = serverPromise.wait(test.io.waitScope);

  test.testConnection(*client, *server);

  KJ_ASSERT(callback.callCount == 1);
}

void expectInvalidCert(kj::StringPtr hostname, TlsCertificate cert,
                       kj::StringPtr message, kj::Maybe<kj::StringPtr> altMessage = nullptr) {
  TlsKeypair keypair = { TlsPrivateKey(HOST_KEY), kj::mv(cert) };
  TlsContext::Options serverOpts;
  serverOpts.defaultKeypair = keypair;
  TlsTest test(TlsTest::defaultClient(), kj::mv(serverOpts));
  ErrorNexus e;

  auto pipe = test.io.provider->newTwoWayPipe();

  auto clientPromise = e.wrap(test.tlsClient.wrapClient(kj::mv(pipe.ends[0]), hostname));
  auto serverPromise = e.wrap(test.tlsServer.wrapServer(kj::mv(pipe.ends[1])));

  clientPromise.then([](kj::Own<kj::AsyncOutputStream>) {
    KJ_FAIL_EXPECT("expected exception");
  }, [message, altMessage](kj::Exception&& e) {
    if (kj::_::hasSubstring(e.getDescription(), message)) {
      return;
    }

    KJ_IF_MAYBE(a, altMessage) {
      if (kj::_::hasSubstring(e.getDescription(), *a)) {
        return;
      }
    }

    KJ_FAIL_EXPECT("exception didn't contain expected message", message,
        altMessage.orDefault(nullptr), e);
  }).wait(test.io.waitScope);
}

KJ_TEST("TLS certificate validation") {
  // Where we've given two possible error texts below, it's because OpenSSL v1 produces the former
  // text while v3 produces the latter. Note that as of this writing, our Windows CI build claims
  // to be v3 but produces v1 text, for reasons I don't care to investigate.
  expectInvalidCert("wrong.com", TlsCertificate(kj::str(VALID_CERT, INTERMEDIATE_CERT)),
                    "Hostname mismatch"_kj, "hostname mismatch"_kj);
  expectInvalidCert("example.com", TlsCertificate(VALID_CERT),
                    "unable to get local issuer certificate"_kj);
  expectInvalidCert("example.com", TlsCertificate(kj::str(EXPIRED_CERT, INTERMEDIATE_CERT)),
                    "certificate has expired"_kj);
  expectInvalidCert("example.com", TlsCertificate(SELF_SIGNED_CERT),
                    "self signed certificate"_kj, "self-signed certificate"_kj);
}

// BoringSSL seems to print error messages differently.
#ifdef OPENSSL_IS_BORINGSSL
#define SSL_MESSAGE_DIFFERENT_IN_BORINGSSL(interesting, boring) boring
#else
#define SSL_MESSAGE_DIFFERENT_IN_BORINGSSL(interesting, boring) interesting
#endif

KJ_TEST("TLS client certificate verification") {
  enum class VerifyClients {
    YES,
    NO
  };
  auto makeServerOptionsForClient = [](
      const TlsContext::Options& clientOptions,
      VerifyClients verifyClients
  ) {
    TlsContext::Options serverOptions = TlsTest::defaultServer();
    serverOptions.verifyClients = verifyClients == VerifyClients::YES;

    // Share the certs between the client and server.
    serverOptions.trustedCertificates = clientOptions.trustedCertificates;

    return serverOptions;
  };

  TlsKeypair selfSignedKeypair = { TlsPrivateKey(HOST_KEY), TlsCertificate(SELF_SIGNED_CERT) };
  TlsKeypair altKeypair = {
      TlsPrivateKey(HOST_KEY2),
      TlsCertificate(kj::str(VALID_CERT2, INTERMEDIATE_CERT)),
  };

  {
    // No certificate loaded in the client: fail
    auto clientOptions = TlsTest::defaultClient();
    auto serverOptions = makeServerOptionsForClient(clientOptions, VerifyClients::YES);
    TlsTest test(kj::mv(clientOptions), kj::mv(serverOptions));

    auto pipe = test.io.provider->newTwoWayPipe();

    auto clientPromise = test.tlsClient.wrapClient(kj::mv(pipe.ends[0]), "example.com")
        .then([](kj::Own<kj::AsyncIoStream> stream) {
      auto promise = stream->readAllBytes();
      return promise.attach(kj::mv(stream));
    });
    auto serverPromise = test.tlsServer.wrapServer(kj::mv(pipe.ends[1]));

    KJ_EXPECT_THROW_RECOVERABLE_MESSAGE(
        SSL_MESSAGE_DIFFERENT_IN_BORINGSSL("peer did not return a certificate",
                                           "PEER_DID_NOT_RETURN_A_CERTIFICATE"),
        serverPromise.ignoreResult().wait(test.io.waitScope));
    KJ_EXPECT_THROW_RECOVERABLE_MESSAGE(
        SSL_MESSAGE_DIFFERENT_IN_BORINGSSL(
            "alert",  // "alert handshake failure" or "alert certificate required"
            "ALERT"), // "ALERT_HANDSHAKE_FAILURE" or "ALERT_CERTIFICATE_REQUIRED"
        clientPromise.ignoreResult().wait(test.io.waitScope));
  }

  {
    // Self-signed certificate loaded in the client: fail
    auto clientOptions = TlsTest::defaultClient();
    clientOptions.defaultKeypair = selfSignedKeypair;

    auto serverOptions = makeServerOptionsForClient(clientOptions, VerifyClients::YES);
    TlsTest test(kj::mv(clientOptions), kj::mv(serverOptions));

    auto pipe = test.io.provider->newTwoWayPipe();

    auto clientPromise = test.tlsClient.wrapClient(kj::mv(pipe.ends[0]), "example.com")
        .then([](kj::Own<kj::AsyncIoStream> stream) {
      auto promise = stream->readAllBytes();
      return promise.attach(kj::mv(stream));
    });
    auto serverPromise = test.tlsServer.wrapServer(kj::mv(pipe.ends[1]));

    KJ_EXPECT_THROW_RECOVERABLE_MESSAGE(
        SSL_MESSAGE_DIFFERENT_IN_BORINGSSL("certificate verify failed",
                                           "CERTIFICATE_VERIFY_FAILED"),
        serverPromise.ignoreResult().wait(test.io.waitScope));
    KJ_EXPECT_THROW_RECOVERABLE_MESSAGE(
        SSL_MESSAGE_DIFFERENT_IN_BORINGSSL("alert unknown ca",
                                           "TLSV1_ALERT_UNKNOWN_CA"),
        clientPromise.ignoreResult().wait(test.io.waitScope));
  }

  {
    // Trusted certificate loaded in the client: success.
    auto clientOptions = TlsTest::defaultClient();
    clientOptions.defaultKeypair = altKeypair;

    auto serverOptions = makeServerOptionsForClient(clientOptions, VerifyClients::YES);
    TlsTest test(kj::mv(clientOptions), kj::mv(serverOptions));

    ErrorNexus e;

    auto pipe = test.io.provider->newTwoWayPipe();

    auto clientPromise = e.wrap(test.tlsClient.wrapClient(kj::mv(pipe.ends[0]), "example.com"));
    auto serverPromise = e.wrap(test.tlsServer.wrapServer(
        kj::AuthenticatedStream { kj::mv(pipe.ends[1]), kj::UnknownPeerIdentity::newInstance() }));

    auto client = clientPromise.wait(test.io.waitScope);
    auto server = serverPromise.wait(test.io.waitScope);

    auto id = server.peerIdentity.downcast<TlsPeerIdentity>();
    KJ_ASSERT(id->hasCertificate());
    KJ_EXPECT(id->getCommonName() == "example.net");

    test.testConnection(*client, *server.stream);
  }

  {
    // If verifyClients is off, client certificate is ignored, even if trusted.
    auto clientOptions = TlsTest::defaultClient();
    auto serverOptions = makeServerOptionsForClient(clientOptions, VerifyClients::NO);
    TlsTest test(kj::mv(clientOptions), kj::mv(serverOptions));

    ErrorNexus e;

    auto pipe = test.io.provider->newTwoWayPipe();

    auto clientPromise = e.wrap(test.tlsClient.wrapClient(kj::mv(pipe.ends[0]), "example.com"));
    auto serverPromise = e.wrap(test.tlsServer.wrapServer(
        kj::AuthenticatedStream { kj::mv(pipe.ends[1]), kj::UnknownPeerIdentity::newInstance() }));

    auto client = clientPromise.wait(test.io.waitScope);
    auto server = serverPromise.wait(test.io.waitScope);

    auto id = server.peerIdentity.downcast<TlsPeerIdentity>();
    KJ_EXPECT(!id->hasCertificate());
  }

  {
    // Non-trusted keys are ignored too (not errors).
    auto clientOptions = TlsTest::defaultClient();
    clientOptions.defaultKeypair = selfSignedKeypair;

    auto serverOptions = makeServerOptionsForClient(clientOptions, VerifyClients::NO);
    TlsTest test(kj::mv(clientOptions), kj::mv(serverOptions));

    ErrorNexus e;

    auto pipe = test.io.provider->newTwoWayPipe();

    auto clientPromise = e.wrap(test.tlsClient.wrapClient(kj::mv(pipe.ends[0]), "example.com"));
    auto serverPromise = e.wrap(test.tlsServer.wrapServer(
        kj::AuthenticatedStream { kj::mv(pipe.ends[1]), kj::UnknownPeerIdentity::newInstance() }));

    auto client = clientPromise.wait(test.io.waitScope);
    auto server = serverPromise.wait(test.io.waitScope);

    auto id = server.peerIdentity.downcast<TlsPeerIdentity>();
    KJ_EXPECT(!id->hasCertificate());
  }
}

class MockConnectionReceiver final: public ConnectionReceiver {
  // This connection receiver allows mocked async connection establishment without the network.

  struct ClientRequest {
    Maybe<Exception> maybeException;
    Own<PromiseFulfiller<Own<AsyncIoStream>>> clientFulfiller;
  };

public:
  MockConnectionReceiver(AsyncIoProvider& provider): provider(provider) {}

  Promise<Own<AsyncIoStream>> accept() override {
    return acceptImpl();
  }

  Promise<AuthenticatedStream> acceptAuthenticated() override {
    return acceptImpl().then([](auto stream) -> AuthenticatedStream {
      return { kj::mv(stream), LocalPeerIdentity::newInstance({}) };
    });
  }

  uint getPort() override {
    return 0;
  }
  void getsockopt(int, int, void*, uint*) override {}
  void setsockopt(int, int, const void*, uint) override {}

  Promise<Own<AsyncIoStream>> connect() {
    // Mock a new successful connection to our receiver.
    return connectImpl();
  }

  Promise<void> badConnect() {
    // Mock a new failed connection to our receiver.
    return connectImpl(KJ_EXCEPTION(DISCONNECTED, "Pipes are leaky")).ignoreResult();
  }

private:
  Promise<Own<AsyncIoStream>> acceptImpl() {
    if (clientRequests.empty()) {
      KJ_ASSERT(!serverFulfiller);
      auto paf = newPromiseAndFulfiller<void>();
      serverFulfiller = kj::mv(paf.fulfiller);
      return paf.promise.then([this] {
        return acceptImpl();
      });
    }

    // This is accepting in FILO order, it shouldn't matter in practice.
    auto request = kj::mv(clientRequests.back());
    clientRequests.removeLast();

    KJ_IF_MAYBE(exception, kj::mv(request.maybeException)) {
      request.clientFulfiller = nullptr;  // The other end had an issue, break the promise.
      return kj::mv(*exception);
    } else {
      auto pipe = provider.newTwoWayPipe();
      request.clientFulfiller->fulfill(kj::mv(pipe.ends[0]));
      return kj::mv(pipe.ends[1]);
    }
  }

  Promise<Own<AsyncIoStream>> connectImpl(Maybe<Exception> maybeException = nullptr) {
    auto paf = newPromiseAndFulfiller<Own<AsyncIoStream>>();
    clientRequests.add(ClientRequest{ kj::mv(maybeException), kj::mv(paf.fulfiller) });

    if (auto fulfiller = kj::mv(serverFulfiller)) {
      fulfiller->fulfill();
    }

    return kj::mv(paf.promise);
  }

  AsyncIoProvider& provider;

  Own<PromiseFulfiller<void>> serverFulfiller;
  Vector<ClientRequest> clientRequests;
};

class TlsReceiverTest final: public TlsTest {
  // TlsReceiverTest augments TlsTest to test TlsConnectionReceiver.
public:
  TlsReceiverTest(): TlsTest() {
    auto baseReceiverPtr = kj::heap<MockConnectionReceiver>(*io.provider);
    baseReceiver = baseReceiverPtr.get();
    receiver = tlsServer.wrapPort(kj::mv(baseReceiverPtr));
  }

  TlsReceiverTest(TlsReceiverTest&&) = delete;
  TlsReceiverTest(const TlsReceiverTest&) = delete;
  TlsReceiverTest& operator=(TlsReceiverTest&&) = delete;
  TlsReceiverTest& operator=(const TlsReceiverTest&) = delete;

  Own<ConnectionReceiver> receiver;
  MockConnectionReceiver* baseReceiver;
};

KJ_TEST("TLS receiver basics") {
  TlsReceiverTest test;

  auto clientPromise = test.baseReceiver->connect().then([&](auto stream) {
    return test.tlsClient.wrapClient(kj::mv(stream), "example.com");
  });
  auto serverPromise = test.receiver->accept();

  auto client = clientPromise.wait(test.io.waitScope);
  auto server = serverPromise.wait(test.io.waitScope);

  test.testConnection(*client, *server);
}

KJ_TEST("TLS receiver experiences pre-TLS error") {
  TlsReceiverTest test;

  KJ_LOG(INFO, "Accepting before a bad connect");
  auto promise = test.receiver->accept();

  KJ_LOG(INFO, "Disappointing our server");
  test.baseReceiver->badConnect();

  // Can't use KJ_EXPECT_THROW_RECOVERABLE_MESSAGE because wait() that returns a value can't throw
  // recoverable exceptions. Can't use KJ_EXPECT_THROW_MESSAGE because non-recoverable exceptions
  // will fork() in -fno-exception which screws up our state.
  promise.then([](auto) {
    KJ_FAIL_EXPECT("expected exception");
  }, [](kj::Exception&& e) {
    KJ_EXPECT(e.getDescription() == "Pipes are leaky");
  }).wait(test.io.waitScope);

  KJ_LOG(INFO, "Trying to load a promise after failure");
  test.receiver->accept().then([](auto) {
    KJ_FAIL_EXPECT("expected exception");
  }, [](kj::Exception&& e) {
    KJ_EXPECT(e.getDescription() == "Pipes are leaky");
  }).wait(test.io.waitScope);
}

KJ_TEST("TLS receiver accepts multiple clients") {
  TlsReceiverTest test;

  auto wrapClient = [&](auto stream) {
    return test.tlsClient.wrapClient(kj::mv(stream), "example.com");
  };

  auto writeToServer = [&](auto client) {
    return test.writeToServer(*client).attach(kj::mv(client));
  };

  auto readFromClient = [&](auto server) {
    return test.readFromClient(*server).attach(kj::mv(server));
  };

  KJ_LOG(INFO, "Requesting a bunch of client connects");
  constexpr auto kClientCount = 20;
  auto clientPromises = Vector<Promise<void>>();
  for (auto i = 0; i < kClientCount; ++i) {
    auto clientPromise = test.baseReceiver->connect().then(wrapClient).then(writeToServer);
    clientPromises.add(kj::mv(clientPromise));
  }

  KJ_LOG(INFO, "Requesting and resolving a bunch of server accepts in sequence");
  for (auto i = 0; i < kClientCount; ++i) {
    // Resolve each receive in sequence like the Supervisor/Network.
    test.receiver->accept().then(readFromClient).wait(test.io.waitScope);
  }

  KJ_LOG(INFO, "Resolving all of our client connects in parallel");
  joinPromises(clientPromises.releaseAsArray()).wait(test.io.waitScope);

  KJ_LOG(INFO, "Requesting one last server accept that we'll never resolve");
  auto extraAcceptPromise = test.receiver->accept().then(readFromClient);
  KJ_EXPECT(!extraAcceptPromise.poll(test.io.waitScope));
}

KJ_TEST("TLS receiver does not stall on client that disconnects before ssl handshake") {
  TlsReceiverTest test;

  auto wrapClient = [&](auto stream) {
    return test.tlsClient.wrapClient(kj::mv(stream), "example.com");
  };

  auto writeToServer = [&](auto client) {
    return test.writeToServer(*client).attach(kj::mv(client));
  };

  auto readFromClient = [&](auto server) {
    return test.readFromClient(*server).attach(kj::mv(server));
  };

  constexpr auto kClientCount = 20;
  auto clientPromises = Vector<Promise<void>>();

  KJ_LOG(INFO, "Requesting the first batch of client connects in parallel");
  for (auto i = 0; i < kClientCount / 2; ++i) {
    auto clientPromise = test.baseReceiver->connect().then(wrapClient).then(writeToServer);
    clientPromises.add(kj::mv(clientPromise));
  }

  KJ_LOG(INFO, "Requesting and resolving a client connect that hangs up before ssl connect");
  KJ_ASSERT(test.baseReceiver->connect().wait(test.io.waitScope));

  KJ_LOG(INFO, "Requesting the second batch of client connects in parallel");
  for (auto i = 0; i < kClientCount / 2; ++i) {
    auto clientPromise = test.baseReceiver->connect().then(wrapClient).then(writeToServer);
    clientPromises.add(kj::mv(clientPromise));
  }

  KJ_LOG(INFO, "Requesting and resolving a bunch of server accepts in sequence");
  for (auto i = 0; i < kClientCount; ++i) {
    test.receiver->accept().then(readFromClient).wait(test.io.waitScope);
  }

  KJ_LOG(INFO, "Resolving all of our client connects in parallel");
  joinPromises(clientPromises.releaseAsArray()).wait(test.io.waitScope);

  KJ_LOG(INFO, "Requesting one last server accept that we'll never resolve");
  auto extraAcceptPromise = test.receiver->accept().then(readFromClient);
  KJ_EXPECT(!extraAcceptPromise.poll(test.io.waitScope));
}

KJ_TEST("TLS receiver does not stall on hung client") {
  TlsReceiverTest test;

  auto wrapClient = [&](auto stream) {
    return test.tlsClient.wrapClient(kj::mv(stream), "example.com");
  };

  auto writeToServer = [&](auto client) {
    return test.writeToServer(*client).attach(kj::mv(client));
  };

  auto readFromClient = [&](auto server) {
    return test.readFromClient(*server).attach(kj::mv(server));
  };

  constexpr auto kClientCount = 20;
  auto clientPromises = Vector<Promise<void>>();

  KJ_LOG(INFO, "Requesting the first batch of client connects in parallel");
  for (auto i = 0; i < kClientCount / 2; ++i) {
    auto clientPromise = test.baseReceiver->connect().then(wrapClient).then(writeToServer);
    clientPromises.add(kj::mv(clientPromise));
  }

  KJ_LOG(INFO, "Requesting and resolving a client connect that never does ssl connect");
  auto hungClient = test.baseReceiver->connect().wait(test.io.waitScope);
  KJ_ASSERT(hungClient);

  KJ_LOG(INFO, "Requesting the second batch of client connects in parallel");
  for (auto i = 0; i < kClientCount / 2; ++i) {
    auto clientPromise = test.baseReceiver->connect().then(wrapClient).then(writeToServer);
    clientPromises.add(kj::mv(clientPromise));
  }

  KJ_LOG(INFO, "Requesting and resolving a bunch of server accepts in sequence");
  for (auto i = 0; i < kClientCount; ++i) {
    test.receiver->accept().then(readFromClient).wait(test.io.waitScope);
  }

  KJ_LOG(INFO, "Resolving all of our client connects in parallel");
  joinPromises(clientPromises.releaseAsArray()).wait(test.io.waitScope);

  KJ_LOG(INFO, "Releasing the hung client");
  hungClient = {};

  KJ_LOG(INFO, "Requesting one last server accept that we'll never resolve");
  auto extraAcceptPromise = test.receiver->accept().then(readFromClient);
  KJ_EXPECT(!extraAcceptPromise.poll(test.io.waitScope));
}

kj::Promise<void> expectRead(kj::AsyncInputStream& in, kj::StringPtr expected) {
  if (expected.size() == 0) return kj::READY_NOW;

  auto buffer = kj::heapArray<char>(expected.size());

  auto promise = in.tryRead(buffer.begin(), 1, buffer.size());
  return promise.then([&in,expected,buffer=kj::mv(buffer)](size_t amount) {
    if (amount == 0) {
      KJ_FAIL_ASSERT("expected data never sent", expected);
    }

    auto actual = buffer.slice(0, amount);
    if (memcmp(actual.begin(), expected.begin(), actual.size()) != 0) {
      KJ_FAIL_ASSERT("data from stream doesn't match expected", expected, actual);
    }

    return expectRead(in, expected.slice(amount));
  });
}

kj::Promise<void> expectEnd(kj::AsyncInputStream& in) {
  static char buffer;

  auto promise = in.tryRead(&buffer, 1, 1);
  return promise.then([](size_t amount) {
    KJ_ASSERT(amount == 0, "expected EOF");
  });
}

KJ_TEST("NetworkHttpClient connect with tlsStarter") {
  auto io = kj::setupAsyncIo();
  auto listener1 = io.provider->getNetwork().parseAddress("127.0.0.1", 0)
      .wait(io.waitScope)->listen();

  auto acceptLoop KJ_UNUSED = listener1->accept().then([](Own<kj::AsyncIoStream> stream) {
    return stream->pumpTo(*stream).attach(kj::mv(stream)).ignoreResult();
  }).eagerlyEvaluate(nullptr);

  HttpClientSettings clientSettings;
  kj::TimerImpl clientTimer(kj::origin<kj::TimePoint>());
  HttpHeaderTable headerTable;
  TlsContext tls;

  auto tlsNetwork = tls.wrapNetwork(io.provider->getNetwork());
  clientSettings.tlsContext = tls;
  auto client = newHttpClient(clientTimer, headerTable,
      io.provider->getNetwork(), *tlsNetwork, clientSettings);
  kj::HttpConnectSettings httpConnectSettings = { false, nullptr };
  kj::TlsStarterCallback tlsStarter;
  httpConnectSettings.tlsStarter = tlsStarter;
  auto request = client->connect(
      kj::str("127.0.0.1:", listener1->getPort()), HttpHeaders(headerTable), httpConnectSettings);

  KJ_ASSERT(tlsStarter != nullptr);

  auto buf = kj::heapArray<char>(4);

  auto promises = kj::heapArrayBuilder<kj::Promise<void>>(2);
  promises.add(request.connection->write("hello", 5));
  promises.add(expectRead(*request.connection, "hello"_kj));
  kj::joinPromisesFailFast(promises.finish())
      .then([io=kj::mv(request.connection)]() mutable {
    io->shutdownWrite();
    return expectEnd(*io).attach(kj::mv(io));
  }).attach(kj::mv(listener1)).wait(io.waitScope);
}

#ifdef KJ_EXTERNAL_TESTS
KJ_TEST("TLS to capnproto.org") {
  kj::AsyncIoContext io = setupAsyncIo();
  TlsContext tls;

  auto network = tls.wrapNetwork(io.provider->getNetwork());
  auto addr = network->parseAddress("capnproto.org", 443).wait(io.waitScope);
  auto stream = addr->connect().wait(io.waitScope);

  kj::StringPtr request =
      "HEAD / HTTP/1.1\r\n"
      "Host: capnproto.org\r\n"
      "Connection: close\r\n"
      "User-Agent: capnp-test/0.6\r\n"
      "\r\n";

  stream->write(request.begin(), request.size()).wait(io.waitScope);

  char buffer[4096];
  size_t n = stream->tryRead(buffer, sizeof(buffer) - 1, sizeof(buffer) - 1).wait(io.waitScope);
  buffer[n] = '\0';
  kj::StringPtr response(buffer, n);

  KJ_ASSERT(response.startsWith("HTTP/1.1 200 OK\r\n"));
}
#endif

}  // namespace
}  // namespace kj

#endif  // KJ_HAS_OPENSSL
