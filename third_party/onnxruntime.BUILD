load("@rules_cc//cc:defs.bzl", "cc_import", "cc_library")

package(default_visibility = ["//visibility:public"])

genrule(
    name = "ort_x64_soname",
    srcs = ["runtimes/linux-x64/native/libonnxruntime.so"],
    outs = ["x64/libonnxruntime.so.1"],
    cmd = "cp $< $@",
)

genrule(
    name = "ort_arm_soname",
    srcs = ["runtimes/linux-arm64/native/libonnxruntime.so"],
    outs = ["arm64/libonnxruntime.so.1"],
    cmd = "cp $< $@",
)

cc_import(
    name = "ort_x64_import",
    shared_library = ":ort_x64_soname",
)

cc_import(
    name = "ort_arm_import",
    shared_library = ":ort_arm_soname",
)

cc_library(
    name = "onnxruntime",
    hdrs = glob(["build/native/include/*.h"]),
    includes = ["build/native/include"],
    deps = select({
        "@platforms//cpu:aarch64": [":ort_arm_import"],
        "//conditions:default": [":ort_x64_import"],
    }),
)
