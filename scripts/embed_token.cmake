# Embed tools/diag-inbox/token as IW_REPORT_TOKEN. The inbox reads the
# same file. The string is a noise filter, not a secret.
if(NOT TOKEN_FILE OR NOT OUT)
  message(FATAL_ERROR "TOKEN_FILE and OUT are required")
endif()
file(READ "${TOKEN_FILE}" raw)
string(STRIP "${raw}" tok)
if(tok STREQUAL "")
  message(FATAL_ERROR "diagnostic token file is empty: ${TOKEN_FILE}")
endif()
string(REGEX MATCH "^[A-Za-z0-9_-]+$" ok "${tok}")
if(NOT ok STREQUAL tok)
  message(FATAL_ERROR "diagnostic token must be letters, digits, _ or -")
endif()
file(WRITE "${OUT}"
"#ifndef IW_REPORT_TOKEN_H
#define IW_REPORT_TOKEN_H
#define IW_REPORT_TOKEN \"${tok}\"
#endif
")
