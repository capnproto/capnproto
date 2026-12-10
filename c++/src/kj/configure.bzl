load("@bazel_skylib//rules:common_settings.bzl", "bool_flag")
load("@rules_cc//cc:cc_library.bzl", "cc_library")
load("@rules_cc//cc/common:cc_common.bzl", "cc_common")
load("@rules_cc//cc/common:cc_info.bzl", "CcInfo")

def _cc_include_dir_impl(ctx):
    # Expose a repo-relative directory (and its generated counterpart) via `includes` (-I),
    # rather than `cc_library.includes` (-isystem, which would silence -DKJ_HEADER_WARNINGS /
    # -DCAPNP_HEADER_WARNINGS in CI) or `include_prefix` (which generates `_virtual_includes`
    # symlinks alongside `src/{kj,capnp}` and breaks `#pragma once` under remote execution
    # whenever a worker materializes the two paths with distinct inodes).
    # Label.repo_root was introduced in Bazel 9; fall back to workspace_root for Bazel 7/8.
    repo_root = ctx.label.repo_root if hasattr(ctx.label, "repo_root") else ctx.label.workspace_root
    rel = (repo_root + "/" if repo_root else "") + ctx.attr.path
    dirs = [rel, ctx.bin_dir.path + "/" + rel]
    if hasattr(ctx, "genfiles_dir") and ctx.genfiles_dir.path != ctx.bin_dir.path:
        dirs.append(ctx.genfiles_dir.path + "/" + rel)
    return [
        CcInfo(
            compilation_context = cc_common.create_compilation_context(
                includes = depset(direct = dirs),
            ),
        ),
    ]

_cc_include_dir = rule(
    implementation = _cc_include_dir_impl,
    attrs = {
        "path": attr.string(mandatory = True),
    },
    provides = [CcInfo],
)

def kj_configure():
    """Generates set of flag, settings for kj configuration.

    Creates kj-defines cc_library with all necessary preprocessor defines.
    """

    # Flags to configure KJ library build.
    bool_flag(
        name = "openssl",
        build_setting_default = False,
    )

    bool_flag(
        name = "zlib",
        build_setting_default = False,
    )

    bool_flag(
        name = "brotli",
        build_setting_default = False,
    )

    bool_flag(
        name = "libdl",
        build_setting_default = False,
    )

    bool_flag(
        name = "deprecate_kj_if_maybe",
        build_setting_default = True,
    )

    bool_flag(
        name = "deprecate_empty_maybe_from_nullptr",
        build_setting_default = True,
    )

    bool_flag(
        name = "debug_memory",
        build_setting_default = False,
    )

    bool_flag(
        name = "assert_arrayptr_counters",
        build_setting_default = False,
    )

    # KJ_IREQUIRE checks are always enabled. This flag is kept for compatibility with existing
    # build configurations only: setting it to False is unsupported and fails the build.
    bool_flag(
        name = "kj_enable_irequire",
        build_setting_default = True,
    )

    bool_flag(
        name = "kj_crc32_hash",
        build_setting_default = False,
    )

    # Settings to use in select() expressions
    native.config_setting(
        name = "use_openssl",
        flag_values = {"openssl": "True"},
        visibility = ["//visibility:public"],
    )

    native.config_setting(
        name = "use_zlib",
        flag_values = {"zlib": "True"},
    )

    native.config_setting(
        name = "use_brotli",
        flag_values = {"brotli": "True"},
    )

    native.config_setting(
        name = "use_libdl",
        flag_values = {"libdl": "True"},
    )

    native.config_setting(
        name = "use_deprecate_kj_if_maybe",
        flag_values = {"deprecate_kj_if_maybe": "True"},
    )

    native.config_setting(
        name = "use_deprecate_empty_maybe_from_nullptr",
        flag_values = {"deprecate_empty_maybe_from_nullptr": "True"},
    )

    native.config_setting(
        name = "use_debug_memory",
        flag_values = {"debug_memory": "True"},
    )

    native.config_setting(
        name = "use_assert_arrayptr_counters",
        flag_values = {"assert_arrayptr_counters": "True"},
    )

    native.config_setting(
        name = "use_kj_enable_irequire",
        flag_values = {"kj_enable_irequire": "True"},
    )

    native.config_setting(
        name = "use_kj_crc32_hash",
        flag_values = {"kj_crc32_hash": "True"},
    )

    _cc_include_dir(
        name = "src_includes",
        path = "src",
    )

    cc_library(
        name = "kj-defines",
        defines = select({
            "//src/kj:use_openssl": ["KJ_HAS_OPENSSL"],
            "//conditions:default": [],
        }) + select({
            "//src/kj:use_zlib": ["KJ_HAS_ZLIB"],
            "//conditions:default": [],
        }) + select({
            "//src/kj:use_brotli": ["KJ_HAS_BROTLI"],
            "//conditions:default": [],
        }) + select({
            "//src/kj:use_libdl": ["KJ_HAS_LIBDL"],
            "//conditions:default": [],
        }) + select({
            "//src/kj:use_deprecate_kj_if_maybe": ["KJ_DEPRECATE_KJ_IF_MAYBE=1"],
            "//conditions:default": ["KJ_DEPRECATE_KJ_IF_MAYBE=0"],
        }) + select({
            "//src/kj:use_deprecate_empty_maybe_from_nullptr": ["KJ_DEPRECATE_EMPTY_MAYBE_FROM_NULLPTR=1"],
            "//conditions:default": ["KJ_DEPRECATE_EMPTY_MAYBE_FROM_NULLPTR=0"],
        }) + select({
            "//src/kj:use_debug_memory": ["KJ_DEBUG_MEMORY=1"],
            "//conditions:default": [],
        }) + select({
            "//src/kj:use_assert_arrayptr_counters": ["KJ_ASSERT_ARRAYPTR_COUNTERS=1"],
            "//conditions:default": [],
        }) + select({
            "//src/kj:use_kj_enable_irequire": ["KJ_ENABLE_IREQUIRE=1"],
            # Unsupported: kj/common.h will fail to compile.
            "//conditions:default": ["KJ_ENABLE_IREQUIRE=0"],
        }) + select({
            "//src/kj:use_kj_crc32_hash": ["KJ_HAS_CRC32=1"],
            "//conditions:default": [],
        }),
        deps = [":src_includes"],
    )
