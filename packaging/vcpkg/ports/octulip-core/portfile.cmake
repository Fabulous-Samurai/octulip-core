vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO Fabulous-Samurai/octulip-core
    REF "v${VERSION}"
    # Update SHA512 once git tag v2.6.0 is published on Fabulous-Samurai/octulip-core
    # (previous v2.4.2 tarball SHA512 retained below until tag publication).
    SHA512 33ca37c45bfe4c00a72e018f9ab6562ccbb6599898b1b430a23f7fb2789c0413e90e6932ffa3e3686014d1894cd085954c632e6bbda14fb4cd620da337a9c3c1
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
