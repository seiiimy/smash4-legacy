# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.20)
# Older reports omit optional fields. Reject enabled or malformed ones
# before compiling a title peer, including direct CMake configurations.
foreach(experiment IN ITEMS widened_single multi_transfer batch_reverse
    adjacent_psq_loads adjacent_psq_stores paired_products inline_leaves fold_countdowns
    paired_math inline_transfers store_groups scalar_mac single_copy indexed_singles)
  string(JSON kind ERROR_VARIABLE json_error TYPE "${report}" ${experiment})
  if(NOT json_error)
    string(JSON enabled GET "${report}" ${experiment})
    if(NOT kind STREQUAL "BOOLEAN" OR enabled)
      message(FATAL_ERROR "Full title peers require standard generation without ${experiment}")
    endif()
  endif()
endforeach()
foreach(counter IN ITEMS adjacent_psq_store_sites adjacent_psq_load_sites
    paired_product_sites inline_leaf_sites countdown_sites paired_math_sites
    inline_transfer_sites store_runs grouped_stores scalar_mac_sites scalar_mac_wide_sites single_copy_sites indexed_single_pairs)
  string(JSON kind ERROR_VARIABLE json_error TYPE "${report}" ${counter})
  if(NOT json_error)
    string(JSON count GET "${report}" ${counter})
    if(NOT kind STREQUAL "NUMBER" OR NOT count STREQUAL "0")
      message(FATAL_ERROR "Full title peers require standard generation without ${counter}")
    endif()
  endif()
endforeach()
# add_subdirectory modifies only its own revision string. A local
# experiment must never link into peers under the parent revision.
get_cmake_property(session_settings VARIABLES)
foreach(setting IN LISTS session_settings)
  if(setting MATCHES "^S4_LOCAL_" OR setting MATCHES "^S4_(TRACE_WAITS|PRIVATE_ATTACHMENT_TRACE|PROFILE_SLICES)$")
    if(${setting})
      message(FATAL_ERROR "Full title peers require ${setting} disabled")
    endif()
  endif()
endforeach()
if(S4_NEUTRAL_LANDING)
  message(FATAL_ERROR "Full title peers require standard gameplay sources")
endif()
