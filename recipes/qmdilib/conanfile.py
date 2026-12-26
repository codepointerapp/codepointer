import os

from conan import ConanFile
from conan.tools.cmake import CMake, CMakeToolchain, cmake_layout
from conan.tools.files import copy, save
from conan.tools.scm import Git


class QmdilibConan(ConanFile):
    name = "qmdilib"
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
            url="https://github.com/diegoiast/qmdilib.git",
            commit="c110d0d24820808dbd16c20c79d6512e3a6aef66")

    def generate(self):
        tc = CMakeToolchain(self)
        tc.cache_variables["QMDILIB_BUILD_EXAMPLES"] = False
        tc.cache_variables["QMDILIB_TESTS"] = False
        tc.cache_variables["QMDILIB_USE_CMAKEFORMAT"] = False
        tc.cache_variables["QMDILIB_USE_MOLD"] = False
        tc.generate()

    def build(self):
        cmake = CMake(self)
        cmake.configure()
        cmake.build()

    def package(self):
        for pattern in ("*.h", "*.hpp"):
            copy(self, pattern, src=os.path.join(self.source_folder, "src"),
                 dst=os.path.join(self.package_folder, "include", "qmdilib"))
        for pattern in ("*.lib", "*.a"):
            copy(self, pattern, src=self.build_folder,
                 dst=os.path.join(self.package_folder, "lib"), keep_path=False)
        # codepointer compiles the plugin framework, which is part of the demos. The
        # module below is loaded by find_package(), and tells where to find it.
        for directory in ("demos/common", "demos/plugin-demo"):
            copy(self, "*", src=os.path.join(self.source_folder, directory),
                 dst=os.path.join(self.package_folder, directory))
        save(self, os.path.join(self.package_folder, "cmake", "qmdilib-source-dir.cmake"),
             'get_filename_component(qmdilib_SOURCE_DIR "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)\n')

    def package_info(self):
        self.cpp_info.libs = ["qmdilib"]
        self.cpp_info.includedirs = ["include/qmdilib"]
        self.cpp_info.set_property("cmake_file_name", "qmdilib")
        self.cpp_info.set_property("cmake_target_name", "qmdilib")
        self.cpp_info.set_property("cmake_build_modules", ["cmake/qmdilib-source-dir.cmake"])
