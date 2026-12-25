import os

from conan import ConanFile
from conan.tools.cmake import CMake, CMakeToolchain, cmake_layout
from conan.tools.files import replace_in_file
from conan.tools.scm import Git


class ImageViewerConan(ConanFile):
    name = "image-viewer"
    version = "0.2"
    package_type = "static-library"
    settings = "os", "compiler", "build_type", "arch"
    options = {"fPIC": [True, False]}
    default_options = {"fPIC": True}
    implements = ["auto_shared_fpic"]

    def layout(self):
        cmake_layout(self)

    def source(self):
        Git(self).fetch_commit(
            url="https://github.com/palacaze/image-viewer.git",
            commit="125ea784f93327b471cd9b6b156285e40e70280a")
        # The install rules exist only in the standalone build, which also forces a
        # shared library and the example.
        cmakelists = os.path.join(self.source_folder, "CMakeLists.txt")
        replace_in_file(self, cmakelists, "set(BUILD_SHARED_LIBS ON)", "")
        replace_in_file(self, cmakelists, "add_subdirectory(example)", "")

    def generate(self):
        tc = CMakeToolchain(self)
        tc.cache_variables["PIV_PREFERRED_QT_VERSION"] = "6"
        tc.generate()

    def build(self):
        cmake = CMake(self)
        cmake.configure()
        cmake.build()

    def package(self):
        CMake(self).install()

    def package_info(self):
        self.cpp_info.libs = ["PalImageViewer"]
        self.cpp_info.set_property("cmake_file_name", "PalImageViewer")
        self.cpp_info.set_property("cmake_target_name", "Pal::ImageViewer")
