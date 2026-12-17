#ifndef RORTHOX_KCONFIG_H
#define RORTHOX_KCONFIG_H
#include "rorthox-config.h"
/* An undefined option, or an option defined to 0, is disabled. */
#define __ARG_PLACEHOLDER_1 0,
#define __take_second_arg(__ignored, value, ...) value
#define __is_defined(x) ___is_defined(x)
#define ___is_defined(x) ____is_defined(__ARG_PLACEHOLDER_##x)
/* The placeholder expands to "0," and must stay bare so the comma splits the arguments. */
/* NOLINTNEXTLINE(bugprone-macro-parentheses) */
#define ____is_defined(arg1_or_junk) __take_second_arg(arg1_or_junk 1, 0)
#define IS_ENABLED(option) __is_defined(option)
#endif
