# JPEGDEC's ESP32-S3 SIMD assembly includes an esp-dsp header that the
# framework ships but doesn't put on the include path. Added here rather than
# in build_flags, where the package path loses its backslashes on Windows.
import os

Import("env")

libs = env.PioPlatform().get_package_dir("framework-arduinoespressif32-libs")
modules = os.path.join(libs, "esp32s3", "include", "espressif__esp-dsp", "modules")
env.Append(CPPPATH=[os.path.join(modules, "fft", "include"), os.path.join(modules, "common", "include")])
