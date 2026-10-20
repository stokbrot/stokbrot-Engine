# Included by CTest after the doctest cases are discovered (see tests/CMakeLists.txt):
# a case whose name ends in "(slow)" gets the label "slow", every other case "fast".
foreach(case IN LISTS stok_tests_TESTS)
    if(case MATCHES "[(]slow[)]$")
        set_tests_properties("${case}" PROPERTIES LABELS slow)
    else()
        set_tests_properties("${case}" PROPERTIES LABELS fast)
    endif()
endforeach()
