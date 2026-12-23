execute_process(COMMAND ${CLI} INPUT_FILE ${DIR}/session.txt
  OUTPUT_VARIABLE actual RESULT_VARIABLE code)
file(READ ${DIR}/session.expected expected)
if(NOT code EQUAL 0 OR NOT actual STREQUAL expected)
  message(FATAL_ERROR "exit ${code}\n--- expected\n${expected}\n--- actual\n${actual}")
endif()
