# spartanport: online play. shadPS4's network and PSN code (shadps4/core/net, core/libraries/{net,
# network,np}, shadnet; GPL-2.0-or-later, see VENDOR.txt) built as its own library. The game's
# network imports resolve here only when online mode is on (runtime.c, spartanport_net.cpp).
find_package(OpenSSL REQUIRED COMPONENTS Crypto SSL)

# cpp-httplib 0.45.0 (MIT, third_party/cpp-httplib, the commit shadPS4 pins): header-only HTTP
# client for shadNet's WebAPI (port 31315). HTTPS through OpenSSL, as upstream.
add_library(spartan_httplib INTERFACE)
target_include_directories(spartan_httplib INTERFACE third_party/cpp-httplib)
target_compile_definitions(spartan_httplib INTERFACE CPPHTTPLIB_OPENSSL_SUPPORT)
find_package(ZLIB REQUIRED)
target_compile_definitions(spartan_httplib INTERFACE CPPHTTPLIB_ZLIB_SUPPORT)
target_link_libraries(spartan_httplib INTERFACE ZLIB::ZLIB OpenSSL::SSL OpenSSL::Crypto ws2_32 crypt32)
find_package(Protobuf CONFIG REQUIRED)

set(SHADNET_PROTO_OUT "${CMAKE_CURRENT_BINARY_DIR}/shadnet_proto_gen")
file(MAKE_DIRECTORY "${SHADNET_PROTO_OUT}")
add_custom_command(
    OUTPUT "${SHADNET_PROTO_OUT}/shadnet.pb.cc" "${SHADNET_PROTO_OUT}/shadnet.pb.h"
    COMMAND protobuf::protoc "--proto_path=${CMAKE_CURRENT_SOURCE_DIR}/shadps4/shadnet"
            "--cpp_out=${SHADNET_PROTO_OUT}" "${CMAKE_CURRENT_SOURCE_DIR}/shadps4/shadnet/shadnet.proto"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shadps4/shadnet/shadnet.proto"
    COMMENT "Generating shadnet protobuf sources" VERBATIM)

# P2P transport: one UDP socket carrying the PS4's P2P datagrams and "TCP over UDP" streams.
set(SPARTAN_NET_CORE
    shadps4/core/net/guest_net.cpp shadps4/core/net/host_net.cpp shadps4/core/net/p2p_codec.cpp
    shadps4/core/net/p2p_crypto.cpp shadps4/core/net/p2p_tcp.cpp shadps4/core/net/p2p_transport.cpp
    shadps4/core/net/p2p_proof.cpp shadps4/core/net/p2p_relay.cpp shadps4/core/net/port_map.cpp)

add_library(wepoll STATIC third_party/wepoll/wepoll.c)
target_include_directories(wepoll PUBLIC third_party/wepoll)
target_link_libraries(wepoll PUBLIC ws2_32)

add_library(spartanportnet_core STATIC ${SPARTAN_NET_CORE})
target_include_directories(spartanportnet_core PUBLIC shim shadps4)
target_compile_definitions(spartanportnet_core PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(spartanportnet_core PRIVATE -Wno-deprecated-declarations -Wno-missing-field-initializers)
target_link_libraries(spartanportnet_core PUBLIC fmt::fmt OpenSSL::Crypto wepoll ws2_32 iphlpapi)

# spartanport: port mapping (PCP, NAT-PMP, the router past VPN adapters) against fake routers.
add_executable(port-map-test EXCLUDE_FROM_ALL ../tests/net/test_port_map.cpp)
target_link_libraries(port-map-test PRIVATE spartanportnet_core)
# spartanport: peer addresses when the server is hosted in a player's home.
add_executable(peer-addr-test EXCLUDE_FROM_ALL ../tests/net/test_peer_addr.cpp
    shadps4/core/libraries/np/np_signaling/np_signaling_transport.cpp)
target_link_libraries(peer-addr-test PRIVATE spartanportnet_core)
# spartanport: the relay for players whose routers block each other (server rules and the game's side).
add_executable(proof-test EXCLUDE_FROM_ALL ../tests/net/test_proof.cpp)
target_link_libraries(proof-test PRIVATE spartanportnet_core)
add_executable(relay-test EXCLUDE_FROM_ALL ../tests/net/test_relay.cpp)
target_link_libraries(relay-test PRIVATE spartanportnet_core)

# shadPS4's own tests for that layer (tests/net, from shadPS4 tests/network, GoogleTest).
find_package(GTest CONFIG QUIET)
if (GTest_FOUND)
    add_executable(net-core-test EXCLUDE_FROM_ALL ../tests/net/test_net_host.cpp
        ../tests/net/test_net_p2p_codec.cpp ../tests/net/test_net_p2p_guest.cpp
        ../tests/net/test_net_p2p_tcp.cpp ../tests/net/test_net_p2p_simulation.cpp)
    target_link_libraries(net-core-test PRIVATE spartanportnet_core GTest::gtest_main)
endif()

# shadNet client (TCP 31313 protocol, protobuf messages), plus account creation.
add_library(spartanportnet_shadnet STATIC shadps4/shadnet/client.cpp shadps4/shadnet/server_probe.cpp
    "${SHADNET_PROTO_OUT}/shadnet.pb.cc" netshim/spartanport_shadnet_account.cpp
    netshim/spartanport_net_version.cpp netshim/spartanport_channel.cpp)
target_include_directories(spartanportnet_shadnet PUBLIC shim shadps4 netshim "${SHADNET_PROTO_OUT}")
target_compile_definitions(spartanportnet_shadnet PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN)
# The release name (EOH_VERSION, e.g. online-test-6 or 1.0) goes in the version report the server sees.
if(NOT DEFINED EOH_VERSION OR EOH_VERSION STREQUAL "")
    set(SPARTAN_NET_RELEASE "dev")
else()
    set(SPARTAN_NET_RELEASE "${EOH_VERSION}")
endif()
target_compile_definitions(spartanportnet_shadnet PRIVATE SPARTAN_NET_VERSION="${SPARTAN_NET_RELEASE}"
    SPARTAN_NET_SCM_DESC="online-dev")
target_compile_options(spartanportnet_shadnet PRIVATE -Wno-deprecated-declarations -Wno-missing-field-initializers)
target_link_libraries(spartanportnet_shadnet PUBLIC fmt::fmt protobuf::libprotobuf OpenSSL::SSL OpenSSL::Crypto ws2_32)

# Tests only: the shadPS4 common pieces that spartanportgpu provides inside the game.
add_library(spartanportnet_testsupport STATIC EXCLUDE_FROM_ALL shim/common/logging/log.cpp
    shadps4/common/path_util.cpp
    shim/common/assert.cpp shadps4/common/thread.cpp shadps4/common/string_util.cpp)
target_include_directories(spartanportnet_testsupport PUBLIC shim shadps4)
target_compile_definitions(spartanportnet_testsupport PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(spartanportnet_testsupport PUBLIC fmt::fmt)

add_executable(shadnet-login-test EXCLUDE_FROM_ALL ../tests/net/test_shadnet_login.cpp)
target_link_libraries(shadnet-login-test PRIVATE spartanportnet_shadnet spartanportnet_testsupport spartan_httplib)

# The PS4 libraries the game calls: libSceNet (sockets), libSceNetCtl, libSceNpManager (sign-in),
# libSceNpMatching2 (rooms) with signaling, the NP handler that talks to shadNet, and later
# libSceNpWebApi / Score / Tus. Registered by spartanport_net.cpp.
file(GLOB SPARTAN_NET_LIBS CONFIGURE_DEPENDS shadps4/core/libraries/net/*.cpp)
list(FILTER SPARTAN_NET_LIBS EXCLUDE REGEX "net_kernel\.cpp$")
set(SPARTAN_NP_LIBS
    shadps4/core/libraries/network/netctl.cpp shadps4/core/libraries/network/net_ctl_obj.cpp
    shadps4/core/libraries/network/http.cpp
    shadps4/core/libraries/np/np_common.cpp shadps4/core/libraries/np/np_manager.cpp
    shadps4/core/libraries/np/signaling_handler.cpp
    shadps4/core/libraries/np/np_handler/np_handler.cpp
    shadps4/core/libraries/np/np_handler/np_handler_auth.cpp
    shadps4/core/libraries/np/np_handler/np_handler_friends.cpp
    shadps4/core/libraries/np/np_handler/np_handler_game_custom_data.cpp
    shadps4/core/libraries/np/np_handler/np_handler_invitation.cpp
    shadps4/core/libraries/np/np_handler/np_handler_profile.cpp
    shadps4/core/libraries/np/np_handler/np_handler_score.cpp
    shadps4/core/libraries/np/np_handler/np_handler_trophy.cpp
    shadps4/core/libraries/np/np_handler/np_handler_tus.cpp
    shadps4/core/libraries/np/np_handler/np_handler_web_api.cpp
    shadps4/core/libraries/np/np_matching2/np_matching2.cpp
    shadps4/core/libraries/np/np_matching2/np_matching2_internal.cpp
    shadps4/core/libraries/np/np_matching2/np_matching2_mm.cpp
    shadps4/core/libraries/np/np_matching2/np_matching2_signaling.cpp
    shadps4/core/libraries/np/np_signaling/np_signaling.cpp
    shadps4/core/libraries/np/np_signaling/np_signaling_helpers.cpp
    shadps4/core/libraries/np/np_signaling/np_signaling_state.cpp
    shadps4/core/libraries/np/np_signaling/np_signaling_transport.cpp)
# libSceNpWebApi (the toolkit's PSN "session" for invitations). The game does not import
# libSceNpWebApi2, which would need libSceHttp2; netshim/spartanport_net_webapi2.cpp drops its
# push events instead.
file(GLOB SPARTAN_NP_WEBAPI CONFIGURE_DEPENDS shadps4/core/libraries/np/np_web_api/*.cpp
    shadps4/core/libraries/np/np_auth/*.cpp shadps4/core/libraries/np/np_score/*.cpp
    shadps4/core/libraries/np/np_tus/*.cpp shadps4/core/libraries/np/np_utility/*.cpp)
list(APPEND SPARTAN_NP_WEBAPI netshim/spartanport_net_webapi2.cpp)
add_library(spartanportnet STATIC ${SPARTAN_NET_LIBS} ${SPARTAN_NP_LIBS} ${SPARTAN_NP_WEBAPI})
target_include_directories(spartanportnet PUBLIC netshim shim shadps4 "${SHADNET_PROTO_OUT}")
target_compile_options(spartanportnet PRIVATE -Wno-deprecated-declarations -Wno-missing-field-initializers)
target_sources(spartanportnet PRIVATE netshim/spartanport_net_users.cpp netshim/spartanport_net_notify.cpp
    netshim/spartanport_net_invite.cpp)
target_link_libraries(spartanportnet PUBLIC spartanportnet_core spartanportnet_shadnet spartan_httplib magic_enum::magic_enum)
find_package(miniupnpc CONFIG REQUIRED)
target_link_libraries(spartanportnet PUBLIC miniupnpc::miniupnpc)
target_sources(spartanportnet PRIVATE netshim/spartanport_net_kernel.cpp netshim/spartanport_net.cpp)
target_sources(spartanportnet_testsupport PRIVATE netshim/spartanport_net_test_support.cpp)
target_include_directories(spartanportnet_testsupport PUBLIC netshim)

# Two copies of this program (host and joiner) play the game's room flow against a shadNet
# server without the game: tests/net/test_np_room.cpp.
add_executable(np-room-test EXCLUDE_FROM_ALL ../tests/net/test_np_room.cpp)
target_link_libraries(np-room-test PRIVATE spartanportnet spartanportnet_testsupport)
# spartanport: connection messages from strangers, and a server that stops answering while signing in.
add_executable(stranger-test EXCLUDE_FROM_ALL ../tests/net/test_stranger.cpp)
target_link_libraries(stranger-test PRIVATE spartanportnet spartanportnet_testsupport)
add_executable(signin-limits-test EXCLUDE_FROM_ALL ../tests/net/test_signin_limits.cpp)
target_link_libraries(signin-limits-test PRIVATE spartanportnet_shadnet spartanportnet_testsupport)
# spartanport: the encrypted connection to the server: only with its key, and never plain instead.
add_executable(channel-test EXCLUDE_FROM_ALL ../tests/net/test_channel.cpp)
target_link_libraries(channel-test PRIVATE spartanportnet_shadnet spartanportnet_testsupport spartan_httplib)

# The game program: online mode is compiled in (SPARTAN_ONLINE_BUILD) and switched on at run time
# with SPARTAN_ONLINE=1 (probe.c, runtime.c). Off, the network imports keep their offline answers.
if (TARGET spartanport-probe)
    target_link_libraries(spartanport-probe PRIVATE spartanportnet)
    target_compile_definitions(spartanport-probe PRIVATE SPARTAN_ONLINE_BUILD)
endif()
