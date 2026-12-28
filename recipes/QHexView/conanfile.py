import os

from conan import ConanFile
from conan.tools.cmake import CMake, CMakeToolchain, cmake_layout
from conan.tools.files import copy
from conan.tools.scm import Git


class QHexViewConan(ConanFile):
    name = "qhexview"
    version = "5.0"
    package_type = "static-library"
    settings = "os", "compiler", "build_type", "arch"
    options = {"fPIC": [True, False]}
    default_options = {"fPIC": True}
    implements = ["auto_shared_fpic"]

    def layout(self):
        cmake_layout(self)

    def source(self):
        Git(self).fetch_commit(
            url="https://github.com/Dax89/QHexView.git",
            commit="34b69cd0965c4e7abfeadc867b23702eacba0082")

    def generate(self):
        tc = CMakeToolchain(self)
        tc.cache_variables["QHEXVIEW_ENABLE_DIALOGS"] = True
        tc.cache_variables["QHEXVIEW_BUILD_EXAMPLE"] = False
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
        self.cpp_info.libs = ["QHexView"]
        self.cpp_info.defines = ["QHEXVIEW_ENABLE_DIALOGS"]
        self.cpp_info.set_property("cmake_file_name", "QHexView")
        self.cpp_info.set_property("cmake_target_name", "QHexView")
