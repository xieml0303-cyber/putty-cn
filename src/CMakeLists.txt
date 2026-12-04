cmake_minimum_required(VERSION 3.7...3.28)
project(putty LANGUAGES C)

# Wire the test_* unit tests into ctest (14 test targets existed with
# zero add_test registrations before 2026-11-01).
enable_testing()

set(CMAKE_C_STANDARD 99)

# cn: 文件传输窗口的界面自检入口（-sftp-win / -sftp-open-fail /
# -confirm-*-selftest）默认编入发布版，方便随时回归；裁剪发行包时用
# -DCN_SFTP_SELFTEST=OFF 去掉 sftpwin.c 末尾那一整段自检代码。
option(CN_SFTP_SELFTEST "Include SFTP window self-test entry points" ON)

include(cmake/setup.cmake)

# Scan the docs directory first, so that when we start calling
# installed_program(), we'll know if we have man pages available
add_subdirectory(doc)

add_compile_definitions(HAVE_CMAKE_H)

include_directories(terminal)

add_library(utils STATIC
  ${GENERATED_COMMIT_C})
add_dependencies(utils cmake_commit_c)
add_subdirectory(utils)
add_subdirectory(stubs)

add_library(logging OBJECT
  logging.c utils/logeventf.c)

add_library(eventloop STATIC
  callback.c timing.c)

add_library(console STATIC
  clicons.c console.c)

add_library(settings STATIC
  cmdline.c settings.c)

add_library(crypto STATIC
  proxy/cproxy.c proxy/sshproxy.c)
add_subdirectory(crypto)

add_library(network STATIC
  errsock.c x11disp.c
  $<TARGET_OBJECTS:logging>
  proxy/proxy.c
  proxy/http.c
  proxy/socks4.c
  proxy/socks5.c
  proxy/telnet.c
  proxy/newmain.c
  proxy/local.c
  proxy/interactor.c)

add_library(keygen STATIC
  import.c)
add_subdirectory(keygen)

add_library(agent STATIC
  sshpubk.c pageant.c aqsync.c)

add_library(guiterminal STATIC
  terminal/terminal.c terminal/bidi.c
  ldisc.c terminal/lineedit.c config.c dialog.c
  $<TARGET_OBJECTS:logging>)

add_library(noterminal STATIC
  stubs/no-term.c ldisc.c)

add_library(all-backends OBJECT
  pinger.c)

add_library(sftpclient STATIC
  psftpcommon.c)
add_subdirectory(ssh)

add_library(otherbackends STATIC
  $<TARGET_OBJECTS:all-backends>
  $<TARGET_OBJECTS:logging>)
add_subdirectory(otherbackends)

add_executable(testcrypt
  test/testcrypt.c sshpubk.c ssh/crc-attack-detector.c)
target_link_libraries(testcrypt
  keygen crypto utils ${platform_libraries})

add_executable(test_bpp
  test/test_bpp.c
  test/test_random.c
  callback.c
  stubs/no-logging.c
  stubs/no-network.c
  stubs/no-agent.c
  stubs/no-ldisc.c
  stubs/no-timing.c
  stubs/no-storage.c
  stubs/no-ca-config.c
  proxy/noproxy.c)
target_link_libraries(test_bpp
  sshclient crypto network utils ${platform_libraries})

add_test(NAME test_bpp COMMAND test_bpp)

add_executable(test_host_strfoo
  utils/host_strchr_internal.c)
target_compile_definitions(test_host_strfoo PRIVATE TEST)
target_link_libraries(test_host_strfoo utils ${platform_libraries})

add_test(NAME test_host_strfoo COMMAND test_host_strfoo)

add_executable(test_decode_utf8
  utils/decode_utf8.c)
target_compile_definitions(test_decode_utf8 PRIVATE TEST)
target_link_libraries(test_decode_utf8 utils ${platform_libraries})

add_test(NAME test_decode_utf8 COMMAND test_decode_utf8)

add_executable(test_unicode_norm
  utils/unicode-norm.c)
target_compile_definitions(test_unicode_norm PRIVATE TEST)
target_link_libraries(test_unicode_norm utils ${platform_libraries})

add_executable(test_tree234
  utils/tree234.c)
target_compile_definitions(test_tree234 PRIVATE TEST)
target_link_libraries(test_tree234 utils ${platform_libraries})

add_test(NAME test_tree234 COMMAND test_tree234)

add_executable(test_wildcard
  utils/wildcard.c)
target_compile_definitions(test_wildcard PRIVATE TEST)
target_link_libraries(test_wildcard utils ${platform_libraries})

add_test(NAME test_wildcard COMMAND test_wildcard)

add_executable(test_cert_expr
  utils/cert-expr.c)
target_compile_definitions(test_cert_expr PRIVATE TEST)
target_link_libraries(test_cert_expr utils ${platform_libraries})

add_test(NAME test_cert_expr COMMAND test_cert_expr)

add_executable(bidi_gettype
  terminal/bidi_gettype.c)
target_link_libraries(bidi_gettype guiterminal utils ${platform_libraries})

add_executable(bidi_test
  terminal/bidi_test.c)
target_link_libraries(bidi_test guiterminal utils ${platform_libraries})

# cn: 本项目只交付 putty 本体（图形界面，含内置 SFTP 双栏）。
#
# 上游的 plink / pscp / psftp / psocks / pageant / puttygen / puttytel
# 已从构建中移除：它们从未随本汉化分支维护，其中 puttytel 甚至无法链接
# （弹窗实现只在 sftpwin.c，而该文件只编进 putty 目标）。
# putty 本体对这些程序零依赖 —— SFTP 走内置 ssh/sftp.c，Pageant 通过
# 共享内存 PageantRequest 通信，缺了 exe 只影响「有没有代理可用」。
#
# 源码文件仍保留在树上，需要时把对应 add_executable 加回来即可。

add_executable(test_conf
  test/test_conf.c
  stubs/no-agent.c
  stubs/no-cmdline-tooltype.c # cmdline.c 引用的前端符号
  stubs/no-console.c         # console.c 不在测试目标里
  stubs/no-callback.c
  stubs/no-gss.c
  stubs/no-ldisc.c
  stubs/no-network.c
  stubs/no-timing.c
  proxy/noproxy.c # FIXME: move this to stubs
)
be_list(test_conf TestConf SSH SERIAL OTHERBACKENDS)
target_link_libraries(test_conf sshclient otherbackends settings network crypto utils ${platform_libraries})

add_test(NAME test_conf COMMAND test_conf)

foreach(subdir ${platform} ${extra_dirs})
  add_subdirectory(${subdir})
endforeach()

# Nasty bodge: we'd like to run this command inside unix/CMakeLists,
# adding the 'charset' library to everything that links with utils.
# But that wasn't allowed until cmake 3.13 (see cmake policy CMP0073),
# and we still have a min cmake version less than that. So we do it
# here instead.
if(platform STREQUAL unix)
  target_link_libraries(utils charset)
endif()

configure_file(cmake/cmake.h.in ${GENERATED_SOURCES_DIR}/cmake.h)
