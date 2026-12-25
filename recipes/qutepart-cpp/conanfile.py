import os

from conan import ConanFile
from conan.tools.cmake import CMake, CMakeToolchain, cmake_layout
from conan.tools.files import copy
from conan.tools.scm import Git


class QutepartConan(ConanFile):
    name = "qutepart-cpp"
    version = "0.1"
    package_type = "static-library"
    settings = "os", "compiler", "build_type", "arch"
    options = {"fPIC": [True, False]}
    default_options = {"fPIC": True}
    implements = ["auto_shared_fpic"]

    def layout(self):
        cmake_layout(self)

    def source(self):
        Git(self).fetch_commit(
            url="https://github.com/diegoiast/qutepart-cpp.git",
            commit="5dffbcf3071cccbb641eba1ca0e171a543c1f926")

    def generate(self):
        tc = CMakeToolchain(self)
        tc.cache_variables["QUTEPART_TESTS"] = False
        tc.cache_variables["QUTEPART_DEMO"] = False
        tc.cache_variables["QUTEPART_USE_CMAKEFORMAT"] = False
        tc.cache_variables["QUTEPART_USE_MOLD"] = False
        tc.generate()

    def build(self):
        cmake = CMake(self)
        cmake.configure()
        cmake.build()

    def package(self):
        copy(self, "*.h", src=os.path.join(self.source_folder, "include"),
             dst=os.path.join(self.package_folder, "include"))
        for pattern in ("*.lib", "*.a"):
            copy(self, pattern, src=self.build_folder,
                 dst=os.path.join(self.package_folder, "lib"), keep_path=False)

    def package_info(self):
        self.cpp_info.libs = ["qutepart"]
        self.cpp_info.set_property("cmake_file_name", "qutepart")
        self.cpp_info.set_property("cmake_target_name", "qutepart")
