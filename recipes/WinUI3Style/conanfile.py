from conan import ConanFile
from conan.tools.cmake import CMake, CMakeToolchain, cmake_layout
from conan.tools.files import collect_libs
from conan.tools.scm import Git


class WinUI3StyleConan(ConanFile):
    name = "winui3style"
    version = "0.4.0"
    package_type = "static-library"
    settings = "os", "compiler", "build_type", "arch"
    options = {"fPIC": [True, False]}
    default_options = {"fPIC": True}
    implements = ["auto_shared_fpic"]

    def layout(self):
        cmake_layout(self)

    def source(self):
        Git(self).fetch_commit(
            url="https://github.com/JulienMaille/WinUI3Style.git",
            commit="788e2c7c607005ccae51881e2499daee7fe340c7")

    def generate(self):
        tc = CMakeToolchain(self)
        tc.cache_variables["WINUI3STYLE_STATIC"] = True
        tc.cache_variables["WINUI3STYLE_BUILD_PLUGIN"] = False
        tc.cache_variables["WINUI3STYLE_BUILD_DEMO"] = False
        tc.cache_variables["WINUI3STYLE_BUILD_BENCHMARKS"] = False
        tc.cache_variables["WINUI3STYLE_BUILD_TESTS"] = False
        tc.cache_variables["WINUI3STYLE_BUILD_NATIVE_TESTS"] = False
        tc.cache_variables["WINUI3STYLE_CLANG_TIDY"] = False
        tc.cache_variables["WINUI_ENABLE_TESTS"] = False
        tc.generate()

    def build(self):
        cmake = CMake(self)
        cmake.configure()
        cmake.build()

    def package(self):
        CMake(self).install()

    def package_info(self):
        self.cpp_info.libs = collect_libs(self)
        self.cpp_info.defines = ["WINUI3STYLE_STATIC"]
        if self.settings.os == "Windows":
            self.cpp_info.system_libs = ["advapi32", "dwmapi", "user32"]
        self.cpp_info.set_property("cmake_file_name", "WinUI3Style")
        self.cpp_info.set_property("cmake_target_name", "winui3style")
