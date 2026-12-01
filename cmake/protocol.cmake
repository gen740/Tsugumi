set(TSUGUMI_PROTOCOL_DIR ${CMAKE_CURRENT_SOURCE_DIR}/protocol)
set(TSUGUMI_GEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated)
# The public Artifact schema uses the lowercase namespace. On a
# case-insensitive volume flatc writes both namespaces into one directory.
# Keep the project RPC directory spelling stable and expose the lowercase
# package as well. On a case-sensitive volume its real package takes priority.
if(APPLE)
  file(MAKE_DIRECTORY "${TSUGUMI_GEN_DIR}/python/Tsugumi")
  file(WRITE "${TSUGUMI_GEN_DIR}/python/tsugumi.py"
    "from os.path import dirname, join\n__path__ = [join(dirname(__file__), 'tsugumi')]\n")
endif()
set(TSUGUMI_SCHEMAS card_parameters artifact card_enums tsugumi_enums view_type rpc_trace rpc_trace_file worker_types data card worker local_worker remote_worker tsugumi service_common agent host agent_link vm_host vm_guest vm_project runtime_state nix_evaluator version_state worker_settings worker_dashboard pack binary_caches host_state save_plan shortcuts web_preferences guide_script agent_catalog)
# Hand-written document schemas. Their fields keep the documents' camelCase keys
# (as agent_catalog does), which flatc warns about.
set(TSUGUMI_DOCUMENT_SCHEMAS project_document project_lock card_document comments_document layout_document demo_index)
list(APPEND TSUGUMI_SCHEMAS ${TSUGUMI_DOCUMENT_SCHEMAS})

function(schema_inputs schema result)
  set(source ${TSUGUMI_PROTOCOL_DIR}/${schema}.fbs)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${source})
  set(inputs ${source})
  file(STRINGS ${source} includes REGEX "^include ")
  foreach(include IN LISTS includes)
    string(REGEX REPLACE "^include \"([^\"]+)\\.fbs\";" "\\1" dependency "${include}")
    schema_inputs(${dependency} nested)
    list(APPEND inputs ${nested})
  endforeach()
  list(REMOVE_DUPLICATES inputs)
  set(${result} ${inputs} PARENT_SCOPE)
endfunction()

# Bindings are generated with the standard flatc into the build tree only.
set(_gen_cpp "")
set(_gen_bfbs "")
foreach(schema ${TSUGUMI_SCHEMAS})
  set(_src ${TSUGUMI_PROTOCOL_DIR}/${schema}.fbs)
  schema_inputs(${schema} _inputs)
  list(APPEND _gen_cpp ${TSUGUMI_GEN_DIR}/cpp/tsugumi/protocol/${schema}_generated.h)
  set(_quiet "")
  if(schema IN_LIST TSUGUMI_DOCUMENT_SCHEMAS OR schema STREQUAL "agent_catalog")
    set(_quiet --no-warnings)
  endif()
  unset(_recursive)
  if(schema STREQUAL "host")
    set(_recursive Host/StructuredValue)
  elseif(schema STREQUAL "agent")
    set(_recursive Agent/Event)
  endif()
  set(_python_fix)
  if(_recursive)
    set(_fix_script "${CMAKE_CURRENT_LIST_DIR}/python-recursive-table.cmake")
    set(_python_fix COMMAND ${CMAKE_COMMAND}
      "-Dmodule=${TSUGUMI_GEN_DIR}/python/Tsugumi/${_recursive}.py" -P ${_fix_script})
    list(APPEND _inputs ${_fix_script})
  endif()
  add_custom_command(
    OUTPUT ${TSUGUMI_GEN_DIR}/cpp/tsugumi/protocol/${schema}_generated.h
    COMMAND ${TSUGUMI_FLATC} ${_quiet} --cpp --scoped-enums --gen-mutable --gen-object-api --gen-compare
            --keep-prefix --include-prefix tsugumi/protocol
            -I ${TSUGUMI_PROTOCOL_DIR} -o ${TSUGUMI_GEN_DIR}/cpp/tsugumi/protocol ${_src}
    COMMAND ${TSUGUMI_FLATC} ${_quiet} --python --gen-object-api --python-typing -I ${TSUGUMI_PROTOCOL_DIR}
            -o ${TSUGUMI_GEN_DIR}/python ${_src}
    ${_python_fix}
    DEPENDS ${_inputs}
    COMMENT "flatc ${schema}.fbs"
    VERBATIM)
endforeach()
foreach(schema tsugumi agent host worker local_worker remote_worker vm_host worker_dashboard)
  schema_inputs(${schema} _inputs)
  list(APPEND _gen_bfbs ${TSUGUMI_GEN_DIR}/bfbs/${schema}.bfbs)
  add_custom_command(
    OUTPUT ${TSUGUMI_GEN_DIR}/bfbs/${schema}.bfbs
    COMMAND ${TSUGUMI_FLATC} -b --schema --bfbs-comments --bfbs-builtins
            -I ${TSUGUMI_PROTOCOL_DIR} -o ${TSUGUMI_GEN_DIR}/bfbs
            ${TSUGUMI_PROTOCOL_DIR}/${schema}.fbs
    DEPENDS ${_inputs}
    VERBATIM)
endforeach()
add_custom_target(tsugumi_protocol_gen DEPENDS ${_gen_cpp} ${_gen_bfbs})

add_library(tsugumi_protocol INTERFACE)
add_dependencies(tsugumi_protocol tsugumi_protocol_gen)
target_include_directories(tsugumi_protocol INTERFACE ${TSUGUMI_GEN_DIR}/cpp ${TSUGUMI_PROTOCOL_DIR}/include)
