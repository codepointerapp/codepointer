import os

from conan import ConanFile
from conan.tools.cmake import CMake, CMakeToolchain, cmake_layout
from conan.tools.files import copy
from conan.tools.scm import Git


class KodoTermConan(ConanFile):
    name = "kodoterm"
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
            url="https://github.com/diegoiast/KodoTerm.git",
            commit="b36e30a25063ca4d86ab8b2608cc4d97c8832c44")

    def generate(self):
        tc = CMakeToolchain(self)
        tc.cache_variables["BUILD_EXAMPLES"] = False
        tc.generate()

    def build(self):
        cmake = CMake(self)
        cmake.configure()
        cmake.build()

    def package(self):
        copy(self, "*.hpp", src=os.path.join(self.source_folder, "include"),
             dst=os.path.join(self.package_folder, "include"))
        # KodoTerm downloads libvterm while configuring, and KodoTerm.hpp includes vterm.h
        copy(self, "vterm*.h",
             src=os.path.join(self.build_folder, "_deps", "libvterm-src", "include"),
             dst=os.path.join(self.package_folder, "include"))
        for pattern in ("*.lib", "*.a"):
            copy(self, pattern, src=self.build_folder,
                 dst=os.path.join(self.package_folder, "lib"), keep_path=False)

    def package_info(self):
        self.cpp_info.libs = ["KodoTerm", "vterm"]
        if self.settings.os == "FreeBSD":
            self.cpp_info.system_libs = ["util"]
        self.cpp_info.set_property("cmake_file_name", "KodoTerm")
        self.cpp_info.set_property("cmake_target_name", "KodoTerm::KodoTerm")
