add_executable(fixture_steps fixtures/steps.cpp)
target_link_libraries(fixture_steps PRIVATE cucumber-cpp GTest::gtest)

add_executable(fixture_server fixtures/server.cpp)
add_executable(fixture_unit_empty ../unit/main.cpp)
target_link_libraries(fixture_unit_empty PRIVATE GTest::gtest)
add_executable(fixture_unit_cases ../unit/main.cpp fixtures/unit.cpp)
target_link_libraries(fixture_unit_cases PRIVATE GTest::gtest)

add_test(NAME runner_regressions
	COMMAND "${RUBY_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run.rb"
		$<TARGET_FILE:fixture_steps> $<TARGET_FILE:fixture_server>
		$<TARGET_FILE:fixture_unit_empty> $<TARGET_FILE:fixture_unit_cases>
		"${CMAKE_COMMAND}" "${CMAKE_CTEST_COMMAND}" "${CMAKE_GENERATOR}"
)
set_tests_properties(runner_regressions PROPERTIES
	LABELS infrastructure
	TIMEOUT 300
	WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
)

add_test(NAME installation_regressions
	COMMAND "${CMAKE_COMMAND}"
		"-DBINARY_DIR=${PROJECT_BINARY_DIR}"
		"-DSOURCE_DIR=${PROJECT_SOURCE_DIR}"
		"-DCONFIGURATION=$<CONFIG>"
		"-DGENERATOR=${CMAKE_GENERATOR}"
		"-DGENERATOR_PLATFORM=${CMAKE_GENERATOR_PLATFORM}"
		"-DGENERATOR_TOOLSET=${CMAKE_GENERATOR_TOOLSET}"
		"-DC_COMPILER=${CMAKE_C_COMPILER}"
		"-DCXX_COMPILER=${CMAKE_CXX_COMPILER}"
		"-DTOOLCHAIN_FILE=${CMAKE_TOOLCHAIN_FILE}"
		"-DMSVC_RUNTIME_LIBRARY=${CMAKE_MSVC_RUNTIME_LIBRARY}"
		"-DPACKAGE=vmf"
		"-DINSTALL_BINDIR=${CMAKE_INSTALL_BINDIR}"
		"-DEXECUTABLE_SUFFIX=${CMAKE_EXECUTABLE_SUFFIX}"
		"-DBUILD_CLI=${BUILD_CLI}"
		"-DSCHEMA_JSON=${BUILD_SCHEMA_JSON}"
		"-DHEADER_JSON=${BUILD_HEADER_JSON}"
		-P "${CMAKE_CURRENT_SOURCE_DIR}/install.cmake"
)
set_tests_properties(installation_regressions PROPERTIES
	LABELS infrastructure
	TIMEOUT 120
)
