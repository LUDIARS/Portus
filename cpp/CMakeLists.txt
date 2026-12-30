cmake_minimum_required(VERSION 3.24)
project(portus VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(PORTUS_BUILD_TESTS "Build the test runner" ON)
option(PORTUS_BUILD_FUZZERS "Build the libFuzzer executables (Clang only)" OFF)
option(PORTUS_BUILD_EXAMPLES "Build the example server" ON)
option(PORTUS_BUILD_TOOLS "Build the command-line tools" ${PROJECT_IS_TOP_LEVEL})
# portus::postgres needs libpq. AUTO builds it when libpq is found, ON requires it, OFF skips it.
set(PORTUS_WITH_POSTGRES "AUTO" CACHE STRING "Build portus::postgres (AUTO, ON or OFF)")
set_property(CACHE PORTUS_WITH_POSTGRES PROPERTY STRINGS AUTO ON OFF)
# portus::web は外のページやフィードを読む側の部品。表が大きいので、使う側が選ぶ。
option(PORTUS_BUILD_WEB "Build portus::web (public fetch, charsets, loose XML, JS text rules)" ${PROJECT_IS_TOP_LEVEL})
option(PORTUS_POSTGRES_LIVE_TESTS "Register the PostgreSQL tests that need PORTUS_POSTGRES_TEST_URL" OFF)

# ビルド時には取得せず、セットアップ済みのパッケージを使う。
find_package(Lorica 0.1 CONFIG REQUIRED)
# MSVC 19.52 以降は /std:c++latest ではなく ISO の /std:c++23 を使う (古い Lorica パッケージにはこの macro が無い)。
if(COMMAND lorica_use_iso_cxx23)
	lorica_use_iso_cxx23()
endif()
find_package(OpenSSL 3.0 REQUIRED)
find_package(Threads REQUIRED)

# OS で中身が変わる部品は <name>_win.cpp / <name>_posix.cpp に分け、ここで選ぶ。
if(WIN32)
	set(portus_os win)
else()
	set(portus_os posix)
endif()

# windows.h の min/max マクロと余分なヘッダを、Portus 自身のターゲットの全 TU で同じように切る (利用側には配らない)。
function(portus_windows_defines target)
	if(WIN32)
		target_compile_definitions(${target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
	endif()
endfunction()

# Lorica の強化は Windows と Linux だけが対象で、macOS では lorica_harden_target が構成を失敗させる。
# macOS ではコンパイラの既定のまま作り、そのことを構成時に知らせる。ほかの環境で強化を黙って外すことはしない。
if(APPLE)
	message(STATUS "Portus: Lorica hardening does not support ${CMAKE_SYSTEM_NAME}; building with the toolchain defaults")
endif()
function(portus_harden_target target)
	if(NOT APPLE)
		lorica_harden_target(${target})
	endif()
endfunction()

add_library(portus STATIC
	src/paging/db.cpp
	src/paging/db_columns.cpp
	src/paging/db_rejected.cpp
	src/paging/keyset.cpp
	src/core/socket.cpp
	src/core/socket_${portus_os}.cpp
	src/core/event_loop.cpp
	src/core/thread_pool.cpp
	src/core/tcp_conn.cpp
	src/core/tls.cpp
	src/core/tls_client.cpp
	src/core/tls_identity.cpp
	src/core/tls_mutual.cpp
	src/core/tls_self_signed.cpp
	src/core/tls_roots.cpp
	src/core/tls_roots_${portus_os}.cpp
	src/core/util.cpp
	src/core/url.cpp
	src/core/json.cpp
	src/core/json_number.cpp
	src/core/json_number_read.cpp
	src/core/read_float.cpp
	src/core/json_key_order.cpp
	src/core/json_wtf8.cpp
	src/core/json_write.cpp
	src/core/json_object_builder.cpp
	src/core/json_parse_meter.cpp
	src/core/json_parse.cpp
	src/core/encoding.cpp
	src/core/crypto.cpp
	src/core/id.cpp
	src/core/env.cpp
	src/core/file_follow.cpp
	src/core/follow_file.cpp
	src/core/follow_file_${portus_os}.cpp
	src/core/stop_signal.cpp
	src/core/stop_signal_${portus_os}.cpp
	src/text/iso8601.cpp
	src/text/utf8_decode.cpp
	src/text/ecma_space.cpp
	src/text/js_number.cpp
	src/text/markup.cpp
	src/paseto/token.cpp
	src/paseto/claims.cpp
	src/paseto/verify.cpp
	src/paseto/key_set.cpp
	src/paseto/key_ring.cpp
	src/paseto/key_refresher.cpp
	src/log/record.cpp
	src/log/format.cpp
	src/log/sink.cpp
	src/log/async_sink.cpp
	src/log/logger.cpp
	src/log/append_file.cpp
	src/log/append_handle.cpp
	src/log/ecmascript_blank.cpp
	src/log/vestigium_day.cpp
	src/log/vestigium_paths.cpp
	src/log/vestigium_text.cpp
	src/log/vestigium_format.cpp
	src/log/vestigium_sweep.cpp
	src/log/vestigium_sink.cpp
	src/log/vestigium_os_${portus_os}.cpp
	src/http/message.cpp
	src/http/reply.cpp
	src/http/body.cpp
	src/http/query.cpp
	src/http/cors.cpp
	src/http/body_limit.cpp
	src/http/fixed_reply.cpp
	src/http/router.cpp
	src/http/server.cpp
	src/http/websocket_upgrade.cpp
	src/http/http_date.cpp
	src/http/cookie_parse.cpp
	src/http/cookie_serialize.cpp
	src/http/multipart_type.cpp
	src/http/multipart_headers.cpp
	src/http/multipart.cpp
	src/http/static_mime.cpp
	src/http/static_path.cpp
	src/http/static_range.cpp
	src/http/static_file_access.cpp
	src/http/static_file_os_${portus_os}.cpp
	src/http/static_files.cpp
	src/ws/frame.cpp
	src/ws/handshake.cpp
	src/ws/socket.cpp
	src/ws/server.cpp
	src/ws/client_handshake.cpp
	src/ws/client.cpp
	src/chain/cbor_failure.cpp
	src/chain/cbor_decode.cpp
	src/chain/cbor_encode.cpp
	src/chain/service_frame.cpp
	src/chain/service_body.cpp
	src/chain/unit_id.cpp
	src/chain/message_names.cpp
	src/chain/message_fields.cpp
	src/chain/message_read.cpp
	src/chain/message_write.cpp
	src/chain/tree.cpp
	src/chain/tree_settle.cpp
	src/chain/tree_stop.cpp
	src/chain/tree_remote.cpp
	src/chain/envelope_split.cpp
	src/chain/host.cpp
	src/chain/host_send.cpp
	src/chain/host_record.cpp
	src/chain/call.cpp
	src/chain/json_text.cpp
	src/chain/json_screen.cpp
	src/chain/json_line.cpp
	src/service/register.cpp
	src/service/trust.cpp
	src/service/session.cpp
	src/service/subjects.cpp
	src/service/watches.cpp
	src/redis/resp.cpp
	src/redis/client.cpp
	src/mqtt/packet.cpp
	src/mqtt/client.cpp
	src/net/cancel_wait.cpp
	src/net/channel.cpp
	src/net/fetch.cpp
	src/push/encrypt.cpp
	src/push/vapid.cpp
	src/push/endpoint.cpp
	src/push/send.cpp
	src/aws/sigv4.cpp
	src/aws/credentials.cpp
	src/aws/s3.cpp
	src/ai/openai.cpp
	src/ai/anthropic.cpp
	src/ai/gemini.cpp
	src/ai/notion.cpp
)
add_library(portus::portus ALIAS portus)
target_include_directories(portus PUBLIC include)
target_compile_features(portus PRIVATE cxx_std_23)
# portus/http_multipart.hpp が lorica::input_budget を受けるので、Lorica::boundary (ヘッダのみ) は利用側にも見せる
target_link_libraries(portus PUBLIC OpenSSL::SSL OpenSSL::Crypto Threads::Threads Lorica::boundary)
portus_harden_target(portus)
portus_windows_defines(portus)
if(WIN32)
	target_link_libraries(portus PUBLIC ws2_32 crypt32)
endif()

if(MSVC)
	# Public headers use UTF-8 and are parsed by the consuming target.
	target_compile_options(portus PRIVATE /W4 PUBLIC $<$<COMPILE_LANGUAGE:CXX>:/utf-8>)
else()
	target_compile_options(portus PRIVATE -Wall -Wextra -Wpedantic)
endif()

# Optional PostgreSQL connection layer. The core library never requires libpq.
set(portus_build_postgres FALSE)
if(PORTUS_WITH_POSTGRES STREQUAL "AUTO")
	find_package(PostgreSQL QUIET)
	set(portus_build_postgres ${PostgreSQL_FOUND})
elseif(PORTUS_WITH_POSTGRES)
	# An explicit request without libpq is a configuration error, not a reason to skip the target.
	find_package(PostgreSQL REQUIRED)
	set(portus_build_postgres TRUE)
endif()
if(portus_build_postgres)
	add_library(portus_postgres STATIC
		src/postgres/policy.cpp
		src/postgres/wire.cpp
		src/postgres/connect.cpp
		src/postgres/result_copy.cpp
		src/postgres/command_outcome.cpp
		src/postgres/connection.cpp
		src/postgres/pool_state.cpp
		src/postgres/connector_threads.cpp
		src/postgres/pool.cpp
		src/postgres/transaction.cpp
	)
	add_library(portus::postgres ALIAS portus_postgres)
	target_compile_features(portus_postgres PRIVATE cxx_std_23)
	target_link_libraries(portus_postgres PUBLIC portus PRIVATE PostgreSQL::PostgreSQL Lorica::boundary Threads::Threads)
	portus_harden_target(portus_postgres)
	portus_windows_defines(portus_postgres)
	if(MSVC)
		target_compile_options(portus_postgres PRIVATE /W4)
	else()
		target_compile_options(portus_postgres PRIVATE -Wall -Wextra -Wpedantic)
	endif()
	message(STATUS "Portus: building portus::postgres with libpq ${PostgreSQL_VERSION_STRING}")
else()
	message(STATUS "Portus: portus::postgres is not built (PORTUS_WITH_POSTGRES=${PORTUS_WITH_POSTGRES})")
endif()

if(PORTUS_BUILD_WEB)
	add_library(portus_web STATIC
		src/web/charset/decode.cpp
		src/web/charset/japanese.cpp
		src/web/charset/jis_table.cpp
		src/web/charset/single_byte_tables.cpp
		src/web/net/declared_charset.cpp
		src/web/net/host_name.cpp
		src/web/net/connect_failure_${portus_os}.cpp
		src/web/net/interfaces_${portus_os}.cpp
		src/web/net/ip_address.cpp
		src/web/net/lookup.cpp
		src/web/net/patience.cpp
		src/web/net/pinned_connection.cpp
		src/web/net/public_fetch.cpp
		src/web/net/public_hop.cpp
		src/web/net/response_reader.cpp
		src/web/net/tls_context.cpp
		src/web/net/url.cpp
		src/web/net/web_url.cpp
		src/web/text/coerce.cpp
		src/web/text/grouped_number.cpp
		src/web/text/lower_case.cpp
		src/web/text/lower_case_table.cpp
		src/web/text/nfkc.cpp
		src/web/text/nfkc_composition_table.cpp
		src/web/text/nfkc_run_table.cpp
		src/web/text/nfkc_text_table.cpp
		src/web/text/pretty_json.cpp
		src/web/text/shape_check.cpp
		src/web/text/text.cpp
		src/web/text/utf8.cpp
		src/web/xml/attributes.cpp
		src/web/xml/doctype.cpp
		src/web/xml/loose_parser.cpp
		src/web/xml/node.cpp
	)
	add_library(portus::web ALIAS portus_web)
	target_include_directories(portus_web PRIVATE src src/web/net)
	target_compile_features(portus_web PUBLIC cxx_std_23)
	target_link_libraries(portus_web PUBLIC portus)
	portus_harden_target(portus_web)
	portus_windows_defines(portus_web)
	if(WIN32)
		target_link_libraries(portus_web PRIVATE iphlpapi)
	endif()
	if(MSVC)
		target_compile_options(portus_web PRIVATE /W4)
	else()
		target_compile_options(portus_web PRIVATE -Wall -Wextra -Wpedantic)
	endif()
endif()

if(PORTUS_BUILD_EXAMPLES)
	add_executable(portus_hello examples/hello_server.cpp)
	target_link_libraries(portus_hello PRIVATE portus)
	portus_harden_target(portus_hello)
	portus_windows_defines(portus_hello)
endif()

# portus-service-key: サービス間の接続に使う鍵を作る。1 つの実行ファイルにする手順は spec/feature/service-key.md
if(PORTUS_BUILD_TOOLS)
	add_library(portus_service_key STATIC
		tools/service_key/make_key.cpp
		tools/service_key/private_file_${portus_os}.cpp
	)
	target_include_directories(portus_service_key PUBLIC tools/service_key)
	target_link_libraries(portus_service_key PUBLIC portus)
	add_executable(portus_service_key_command tools/service_key/main.cpp)
	set_target_properties(portus_service_key_command PROPERTIES OUTPUT_NAME portus-service-key)
	target_link_libraries(portus_service_key_command PRIVATE portus_service_key)
	foreach(target portus_service_key portus_service_key_command)
		portus_harden_target(${target})
		portus_windows_defines(${target})
		if(MSVC)
			target_compile_options(${target} PRIVATE /W4)
		else()
			target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
		endif()
	endforeach()
endif()

if(PORTUS_BUILD_TESTS)
	enable_testing()
	add_executable(portus_tests
		tests/main.cpp
		tests/scoped_env.cpp
		tests/keyset_test.cpp
		tests/db_test.cpp
		tests/core_test.cpp
		tests/json_test.cpp
		tests/read_float_test.cpp
		tests/crypto_test.cpp
		tests/text_test.cpp
		tests/paseto_test.cpp
		tests/paseto_sign.cpp
		tests/paseto_refresh_test.cpp
		tests/file_follow_test.cpp
		tests/log_test.cpp
		tests/vestigium_test.cpp
		tests/http_test.cpp
		tests/http_cookie_test.cpp
		tests/http_multipart_test.cpp
		tests/http_static_test.cpp
		tests/server_test.cpp
		tests/tls_test.cpp
		tests/tls_certificate.cpp
		tests/tls_mutual_test.cpp
		tests/tls_roots_test.cpp
		tests/http_routing_test.cpp
		tests/server_options_test.cpp
		tests/server_drain_test.cpp
		tests/stop_signal_test.cpp
		tests/ws_test.cpp
		tests/ws_client_test.cpp
		tests/http_websocket_test.cpp
		tests/redis_test.cpp
		tests/mqtt_test.cpp
		tests/net_test.cpp
		tests/push_test.cpp
		tests/aws_test.cpp
		tests/cbor_test.cpp
		tests/service_frame_test.cpp
		tests/chain_message_test.cpp
		tests/chain_tree_test.cpp
		tests/chain_host_test.cpp
		tests/chain_call_test.cpp
		tests/chain_random_test.cpp
		tests/chain_wire_test.cpp
		tests/chain_duplex_test.cpp
		tests/chain_status_only_test.cpp
		tests/chain_json_test.cpp
		tests/service_trust_test.cpp
		tests/service_session_test.cpp
		tests/service_subject_test.cpp
	)
	# augur/contract_runtime.hpp の inline 関数 (mtime_ms・utf8_path) は機能検査マクロで本体が変わる。
	# libportus (C++23) と同じ実行ファイルへ入れる TU は libportus と同じ標準で読み、定義を 1 つにする (ODR)。
	# portus/markup.hpp は C++20 以降が要るので、そのテストもここに置く。
	add_library(portus_tests_cxx23 OBJECT tests/augur_runtime_test.cpp tests/markup_test.cpp)
	target_compile_features(portus_tests_cxx23 PRIVATE cxx_std_23)
	target_link_libraries(portus_tests_cxx23 PRIVATE portus)
	portus_harden_target(portus_tests_cxx23)
	portus_windows_defines(portus_tests_cxx23)
	# json_test は Json::parse に渡す lorica::input_budget を自分で作る
	target_link_libraries(portus_tests PRIVATE portus portus_tests_cxx23 Lorica::boundary)
	portus_harden_target(portus_tests)
	portus_windows_defines(portus_tests)
	add_test(NAME portus_tests COMMAND portus_tests)

	if(TARGET portus_service_key)
		add_executable(portus_service_key_tests
			tests/main.cpp
			tests/service_key/make_key_test.cpp
			tests/service_key/reading_rights_${portus_os}.cpp
		)
		target_include_directories(portus_service_key_tests PRIVATE tests)
		target_link_libraries(portus_service_key_tests PRIVATE portus_service_key)
		portus_harden_target(portus_service_key_tests)
		portus_windows_defines(portus_service_key_tests)
		add_test(NAME portus_service_key_tests COMMAND portus_service_key_tests)
	endif()

	if(TARGET portus_web)
		add_executable(portus_web_tests
			tests/main.cpp
			tests/web/charset_test.cpp
			tests/web/loose_xml_test.cpp
			tests/web/public_address_test.cpp
			tests/web/public_fetch_test.cpp
			tests/web/shape_check_test.cpp
			tests/web/text_test.cpp
			tests/web/url_test.cpp
		)
		target_include_directories(portus_web_tests PRIVATE tests)
		target_link_libraries(portus_web_tests PRIVATE portus_web)
		portus_harden_target(portus_web_tests)
		portus_windows_defines(portus_web_tests)
		add_test(NAME portus_web_tests COMMAND portus_web_tests)
	endif()

	if(TARGET portus_postgres)
		# A separate runner keeps portus_tests free of libpq. Both share the minimal test frame.
		add_executable(portus_postgres_tests
			tests/main.cpp
			tests/postgres_policy_test.cpp
			tests/postgres_wire_test.cpp
			tests/postgres_transaction_test.cpp
			tests/postgres_pool_state_test.cpp
			tests/postgres_pool_test.cpp
			tests/postgres_connector_threads_test.cpp
		)
		# The live runner talks to the database named by PORTUS_POSTGRES_TEST_URL at run time.
		add_executable(portus_postgres_live_tests
			tests/main.cpp
			tests/postgres_live_test.cpp
		)
		foreach(postgres_test IN ITEMS portus_postgres_tests portus_postgres_live_tests)
			target_include_directories(${postgres_test} PRIVATE src/postgres)
			target_link_libraries(${postgres_test} PRIVATE portus_postgres PostgreSQL::PostgreSQL)
			portus_harden_target(${postgres_test})
			portus_windows_defines(${postgres_test})
			if(MSVC)
				target_compile_options(${postgres_test} PRIVATE /W4)
			else()
				target_compile_options(${postgres_test} PRIVATE -Wall -Wextra -Wpedantic)
			endif()
		endforeach()
		add_test(NAME portus_postgres_tests COMMAND portus_postgres_tests)
		set(portus_postgres_ctest portus_postgres_tests)
		if(PORTUS_POSTGRES_LIVE_TESTS)
			add_test(NAME portus_postgres_live_tests COMMAND portus_postgres_live_tests)
			list(APPEND portus_postgres_ctest portus_postgres_live_tests)
		endif()
		if(WIN32)
			# The tests load libpq.dll at run time. ON treats a missing DLL like a missing libpq. AUTO keeps the
			# optional target optional: a static libpq or a DLL already on PATH needs no change, so say so and go on.
			set(portus_libpq_dll_hint "${PostgreSQL_LIBRARY_DIRS}/../bin")
			if(PORTUS_WITH_POSTGRES STREQUAL "AUTO")
				find_path(PORTUS_LIBPQ_DLL_DIR NAMES libpq.dll HINTS "${portus_libpq_dll_hint}")
			else()
				find_path(PORTUS_LIBPQ_DLL_DIR NAMES libpq.dll HINTS "${portus_libpq_dll_hint}" REQUIRED)
			endif()
			if(PORTUS_LIBPQ_DLL_DIR)
				set_tests_properties(${portus_postgres_ctest} PROPERTIES
					ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${PORTUS_LIBPQ_DLL_DIR}")
			else()
				message(STATUS "Portus: libpq.dll not found next to libpq; the PostgreSQL tests use PATH as it is")
			endif()
		endif()
	endif()
	# 復号器ごとの fuzz のハーネス。コーパスは libFuzzer が無い環境でも全件を流す (AIFormat cpp/RULE_CODE_CPP.md §C3.8)。
	foreach(fuzz_target IN ITEMS cbor service_frame chain_message chain_json)
		set(fuzz_corpus "${CMAKE_CURRENT_SOURCE_DIR}/fuzz/chain/corpus/${fuzz_target}")
		add_executable(fuzz_corpus_${fuzz_target} fuzz/replay_main.cpp fuzz/chain/fuzz_${fuzz_target}.cpp)
		target_link_libraries(fuzz_corpus_${fuzz_target} PRIVATE portus)
		portus_harden_target(fuzz_corpus_${fuzz_target})
		portus_windows_defines(fuzz_corpus_${fuzz_target})
		add_test(NAME fuzz_corpus_${fuzz_target} COMMAND fuzz_corpus_${fuzz_target} "${fuzz_corpus}")
		set_tests_properties(fuzz_corpus_${fuzz_target} PROPERTIES LABELS sanitize)
		if(PORTUS_BUILD_FUZZERS)
			add_executable(fuzz_${fuzz_target} fuzz/chain/fuzz_${fuzz_target}.cpp)
			target_link_libraries(fuzz_${fuzz_target} PRIVATE portus)
			portus_harden_target(fuzz_${fuzz_target})
			target_link_options(fuzz_${fuzz_target} PRIVATE -fsanitize=fuzzer)
		endif()
	endforeach()
	# 公開ヘッダ augur/contract_runtime.hpp が C++17 で読めることだけを確かめる。どの実行ファイルにもリンクしない。
	add_library(portus_augur_cxx17_check OBJECT tests/augur_cxx17_check.cpp)
	set_target_properties(portus_augur_cxx17_check PROPERTIES CXX_STANDARD 17)
	target_link_libraries(portus_augur_cxx17_check PRIVATE portus)
	portus_harden_target(portus_augur_cxx17_check)
	portus_windows_defines(portus_augur_cxx17_check)
endif()
