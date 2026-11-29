# System pkg-config packages: fftw3f, alsa, libconfig, libpulse-simple.
# rules_foreign_cc hides those, so this genrule calls the system cmake with
# the sandbox off. --config=pi on the Pi uses the Pi's gcc and the same apt
# libraries. The host file-replay test uses the same rule.
genrule(
    name = "odaslive",
    srcs = glob(
        ["**"],
        exclude = ["**/.git/**"],
    ),
    outs = [
        "odaslive",
        "libodas.so",
    ],
    cmd = """
set -euo pipefail
src=$$(dirname $(location CMakeLists.txt))
build=$$(mktemp -d)
cmake -S "$$src" -B "$$build" \\
  -DCMAKE_BUILD_TYPE=Release \\
  -DCMAKE_C_COMPILER=gcc \\
  -DCMAKE_CXX_COMPILER=g++ \\
  -DODAS_INSTALL_EXECUTABLES=ON
cmake --build "$$build" -j"$$(nproc)" --target odaslive
cp "$$build/bin/odaslive" $(location odaslive)
cp "$$build/lib/libodas.so" $(location libodas.so)
chmod 0755 $(location odaslive)
patchelf --set-rpath '$$ORIGIN' $(location odaslive)
rm -rf "$$build"
""",
    tags = [
        "local",
        "no-sandbox",
    ],
    visibility = ["//visibility:public"],
)
