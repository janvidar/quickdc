#
## Fuzzers of what others can send: hubs, peers, users of the local hub, and the
## files and pages that are fetched. Built with QUICKDC_FUZZ, run by fuzz.sh.
#

add_custom_target(fuzzers)

foreach(name adcparser adc_client adc_hub adc_peer nmdc_client nmdc_hub
        bbspost chat filelist http json url xml)
    add_executable(fuzz_${name} fuzz_${name}.cpp strndup.cpp)
    target_link_libraries(fuzz_${name} PRIVATE quickdc::quickdc)
    target_link_options(fuzz_${name} PRIVATE -fsanitize=fuzzer -Wl,--wrap=strndup)
    set_target_properties(fuzz_${name} PROPERTIES
        CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON
        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/fuzz)
    add_dependencies(fuzzers fuzz_${name})
endforeach()
