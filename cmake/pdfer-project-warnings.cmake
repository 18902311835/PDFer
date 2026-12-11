# Project warning levels belong to first-party targets. MuPDF's own /W0
# must not override a directory-wide /W4 on every third-party compilation.
if(MSVC)
    foreach(_pdfer_warning_target PDFer pdfer_pdf2md pdfer_reader_tests
            pdfer_edit_gui_tests pdfer_markdown_tests pdfer_ocr_tests pdfer_edit_tests)
        if(TARGET ${_pdfer_warning_target})
            target_compile_options(${_pdfer_warning_target} PRIVATE /W4)
        endif()
    endforeach()
endif()
