idf_component_register(SRCS "main.c" "wifi.c" "portal_util.c"
                       INCLUDE_DIRS "."
                       EMBED_TXTFILES "setup.html")

# The setup network's name and password, plus the QR label to print. Made once, on the
# first build, and then reused, so a printed label keeps working. See tools/setup_label.py.
idf_build_get_property(python PYTHON)
idf_build_get_property(project_dir PROJECT_DIR)
execute_process(
    COMMAND ${python} "${project_dir}/tools/setup_label.py" "${project_dir}/setup_wifi"
    RESULT_VARIABLE label_result)
if(NOT label_result EQUAL 0)
    message(FATAL_ERROR "tools/setup_label.py failed")
endif()
target_include_directories(${COMPONENT_LIB} PRIVATE "${project_dir}/setup_wifi")
