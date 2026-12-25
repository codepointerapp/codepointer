from conan import ConanFile
from conan.tools.cmake import CMake, CMakeToolchain, cmake_layout
from conan.tools.files import collect_libs
from conan.tools.scm import Git


class LspFrameworkConan(ConanFile):
    name = "lsp-framework"
    version = "2.0.0"
    package_type = "static-library"
    settings = "os", "compiler", "build_type", "arch"
    options = {"fPIC": [True, False]}
    default_options = {"fPIC": True}
    implements = ["auto_shared_fpic"]

    def layout(self):
        cmake_layout(self)

    def source(self):
        Git(self).fetch_commit(
            url="https://github.com/leon-bckl/lsp-framework.git",
            commit="a4389dda08c8151446826b3c23e38f7e7d1407cc")

    def generate(self):
        tc = CMakeToolchain(self)
        tc.cache_variables["LSP_INSTALL"] = True
        tc.cache_variables["LSP_BUILD_EXAMPLES"] = False
        tc.cache_variables["LSP_BUILD_TESTS"] = False
        tc.generate()

    def build(self):
        cmake = CMake(self)
        cmake.configure()
        cmake.build()

    def package(self):
        CMake(self).install()

    def package_info(self):
        self.cpp_info.libs = collect_libs(self)
        if self.settings.os == "Windows":
            self.cpp_info.system_libs = ["ws2_32"]
        self.cpp_info.set_property("cmake_file_name", "lsp")
        self.cpp_info.set_property("cmake_target_name", "lsp")
