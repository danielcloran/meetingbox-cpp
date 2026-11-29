"""Build whisper.cpp (pinned commit) with the machine's own gcc.

The repository rule runs on the execution machine, so a native Pi build
produces an aarch64 library and a host build produces an x86_64 library.
Do not link this into an x86_64 -> aarch64 cross binary.
"""

def _whisper_cpp_impl(ctx):
    ctx.download_and_extract(
        url = ["https://github.com/ggml-org/whisper.cpp/archive/79b11911d9d38c4be2fc7dc8b4efeff3324c090f.tar.gz"],
        sha256 = "083d9a199b1c430580b588c328005a76afc99286111d07d14c2152096d159b20",
        stripPrefix = "whisper.cpp-79b11911d9d38c4be2fc7dc8b4efeff3324c090f",
    )
    ctx.execute(
        [
            "cmake",
            "-S",
            ".",
            "-B",
            "build",
            "-DCMAKE_BUILD_TYPE=Release",
            "-DCMAKE_C_COMPILER=/usr/bin/gcc",
            "-DCMAKE_CXX_COMPILER=/usr/bin/g++",
            "-DWHISPER_BUILD_TESTS=OFF",
            "-DWHISPER_BUILD_EXAMPLES=OFF",
            "-DBUILD_SHARED_LIBS=ON",
            "-DGGML_NATIVE=OFF",
            "-DCMAKE_INSTALL_PREFIX=install",
            "-DCMAKE_INSTALL_RPATH=$ORIGIN",
            "-DCMAKE_BUILD_WITH_INSTALL_RPATH=ON",
        ],
        quiet = False,
    )
    ctx.execute(["cmake", "--build", "build", "--parallel", "4"], quiet = False)
    ctx.execute(["cmake", "--install", "build"], quiet = False)
    ctx.file("BUILD.bazel", """
load("@rules_cc//cc:defs.bzl", "cc_import", "cc_library")

package(default_visibility = ["//visibility:public"])

cc_import(name = "libggml_base", shared_library = "install/lib/libggml-base.so.1")
cc_import(name = "libggml_cpu", shared_library = "install/lib/libggml-cpu.so.1")
cc_import(name = "libggml", shared_library = "install/lib/libggml.so.1")
cc_import(name = "libwhisper_so", shared_library = "install/lib/libwhisper.so.1")

cc_library(
    name = "whisper",
    hdrs = glob(["install/include/*.h"]),
    includes = ["install/include"],
    deps = [
        ":libwhisper_so",
        ":libggml",
        ":libggml_cpu",
        ":libggml_base",
    ],
)
""")

whisper_cpp = repository_rule(
    implementation = _whisper_cpp_impl,
)
