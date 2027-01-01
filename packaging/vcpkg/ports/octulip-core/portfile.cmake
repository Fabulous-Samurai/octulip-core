vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO Fabulous-Samurai/octulip-core
    REF "v${VERSION}"
    SHA512 cb560b724703453fccd044a3f60bc9dfa65fc0f4606e81ab313a3d460699609278cf889f63cead51b925c96566b92a1f70e0078e4d2510718e38eed41257648b
    HEAD_REF master
)

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        -DOCTULIP_HEADER_ONLY=ON
        -DBUILD_TESTING=OFF
        -DBUILD_BENCHMARKS=OFF
        -DBUILD_EXAMPLES=OFF
        -DOCTULIP_ENABLE_EXPERIMENTAL=OFF
        -DOCTULIP_ENABLE_LICENSING=OFF
)

vcpkg_cmake_install()

vcpkg_cmake_config_fixup(PACKAGE_NAME Octulip CONFIG_PATH lib/cmake/Octulip)

file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug")

vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
