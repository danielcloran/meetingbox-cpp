load("@rules_cc//cc:defs.bzl", "cc_library")

# The same translation units pymicro-features 2.0.2 builds. FIXED_POINT=16
# matches MicroFrontend in that package. kiss_fft_int16.cc includes the
# kissfft sources inside namespace kissfft_fixed16.
cc_library(
    name = "frontend",
    srcs = [
        "tensorflow/lite/experimental/microfrontend/lib/fft.cc",
        "tensorflow/lite/experimental/microfrontend/lib/fft_util.cc",
        "tensorflow/lite/experimental/microfrontend/lib/filterbank.cc",
        "tensorflow/lite/experimental/microfrontend/lib/filterbank_util.cc",
        "tensorflow/lite/experimental/microfrontend/lib/frontend.cc",
        "tensorflow/lite/experimental/microfrontend/lib/frontend_util.cc",
        "tensorflow/lite/experimental/microfrontend/lib/kiss_fft_int16.cc",
        "tensorflow/lite/experimental/microfrontend/lib/log_lut.cc",
        "tensorflow/lite/experimental/microfrontend/lib/log_scale.cc",
        "tensorflow/lite/experimental/microfrontend/lib/log_scale_util.cc",
        "tensorflow/lite/experimental/microfrontend/lib/noise_reduction.cc",
        "tensorflow/lite/experimental/microfrontend/lib/noise_reduction_util.cc",
        "tensorflow/lite/experimental/microfrontend/lib/pcan_gain_control.cc",
        "tensorflow/lite/experimental/microfrontend/lib/pcan_gain_control_util.cc",
        "tensorflow/lite/experimental/microfrontend/lib/window.cc",
        "tensorflow/lite/experimental/microfrontend/lib/window_util.cc",
    ],
    # kiss_fft_int16.cc includes these sources inside a namespace. They have
    # to be inputs of that compile, not only separate translation units.
    textual_hdrs = [
        "kissfft/kiss_fft.cc",
        "kissfft/tools/kiss_fftr.cc",
    ],
    hdrs = glob([
        "kissfft/**/*.h",
        "kissfft/**/*.hh",
        "tensorflow/lite/experimental/microfrontend/lib/*.h",
    ]),
    copts = [
        "-DFIXED_POINT=16",
        "-std=c++17",
    ],
    includes = [
        ".",
        "kissfft",
    ],
    visibility = ["//visibility:public"],
)
