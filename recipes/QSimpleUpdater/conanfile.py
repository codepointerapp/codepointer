import os

from conan import ConanFile
from conan.tools.cmake import CMake, CMakeToolchain, cmake_layout
from conan.tools.files import collect_libs, copy
from conan.tools.scm import Git


class QSimpleUpdaterConan(ConanFile):
    name = "qsimpleupdater"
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
            url="https://github.com/alex-spataru/QSimpleUpdater.git",
            commit="e474328219af4a432fd105f0bf449f4fe421c1e5")

    def generate(self):
        tc = CMakeToolchain(self)
        tc.cache_variables["QSIMPLE_UPDATER_BUILD_TESTS"] = False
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
        self.cpp_info.libs = collect_libs(self)
        self.cpp_info.set_property("cmake_file_name", "QSimpleUpdater")
        self.cpp_info.set_property("cmake_target_name", "QSimpleUpdater")
