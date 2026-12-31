"""Support rule to invoke capnp compiler."""

capnp_provider = provider("Capnproto Provider", fields = {
    "includes": "includes for this target (transitive)",
    "inputs": "src + data for the target",
    "src_prefix": "src_prefix of the target",
})

def _workspace_path(label, path):
    # Label.repo_root was introduced in Bazel 9; fall back to workspace_root for Bazel 7/8.
    repo_root = label.repo_root if hasattr(label, "repo_root") else label.workspace_root
    if repo_root == "":
        return path
    return repo_root + "/" + path

def _capnp_gen_impl(ctx):
    label = ctx.label
    src_prefix = _workspace_path(label, ctx.attr.src_prefix) if ctx.attr.src_prefix != "" else ""
    includes = []

    inputs = ctx.files.srcs + ctx.files.data
    for dep_target in ctx.attr.deps:
        includes += dep_target[capnp_provider].includes
        inputs += dep_target[capnp_provider].inputs

    if src_prefix != "":
        includes.append(src_prefix)

    system_include = ctx.files._capnp_system[0].dirname.removesuffix("/capnp")

    gen_dir = ctx.var["GENDIR"]
    out_dir = gen_dir
    if src_prefix != "":
        out_dir = out_dir + "/" + src_prefix

    cc_out = "-o%s:%s" % (ctx.executable.capnpc_plugin.path, out_dir)
    args = ctx.actions.args()
    args.add_all(["compile", "--verbose", cc_out])

    # Use a depset to ensure we don't pass duplicated include directives
    args.add_all(["-I" + inc for inc in depset(includes + [system_include]).to_list()])

    if src_prefix == "":
        # guess src_prefix for generated files
        for src in ctx.files.srcs:
            if src.path.startswith(gen_dir):
                src_prefix = gen_dir
                break

    if src_prefix != "":
        args.add_all(["--src-prefix", src_prefix])

    args.add_all([s for s in ctx.files.srcs])

    ctx.actions.run(
        inputs = inputs + ctx.files._capnp_system,
        outputs = ctx.outputs.outs,
        executable = ctx.executable._capnpc,
        arguments = [args],
        mnemonic = "GenCapnp",
        # The compiler runs the plugins, so they need their runfiles too, such as the shared
        # libraries that a dynamically linked plugin loads.
        tools = [
            ctx.attr.capnpc_plugin[DefaultInfo].files_to_run,
            ctx.attr._capnpc_capnp[DefaultInfo].files_to_run,
        ],
    )

    return [
        capnp_provider(
            includes = includes,
            inputs = inputs,
            src_prefix = src_prefix,
        ),
    ]

capnp_gen = rule(
    attrs = {
        "srcs": attr.label_list(allow_files = True),
        "deps": attr.label_list(providers = [capnp_provider]),
        "data": attr.label_list(allow_files = True),
        "outs": attr.output_list(),
        "src_prefix": attr.string(),
        "capnpc_plugin": attr.label(executable = True, allow_single_file = True, cfg = "exec", mandatory = True),
        "_capnpc": attr.label(executable = True, allow_single_file = True, cfg = "exec", default = "@capnp-cpp//src/capnp:capnp_tool"),
        "_capnpc_capnp": attr.label(executable = True, allow_single_file = True, cfg = "exec", default = "@capnp-cpp//src/capnp:capnpc-capnp"),
        "_capnp_system": attr.label(default = "@capnp-cpp//src/capnp:capnp_system_library"),
    },
    output_to_genfiles = True,
    implementation = _capnp_gen_impl,
)
