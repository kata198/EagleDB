/********************************************************************************
    Eagle/EagleDB/EagleSQL -- jemalloc_or_slow.h

    Copyright (c) 2026 Timothy Savannah

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; version 2 of the License only.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program as LICENSE; if not, see <https://www.gnu.org/licenses/>

SPDX-License-Identifier: GPL-2.0-only

    jemalloc_or_slow - Redirect memory allocation depending on debug flags.

        If ALLOC_SLOW is defined ( -DALLOC_SLOW=1 during compilation ), we will use the system malloc/free implementation, as it is compatible
          with debug tools like address sanitizer.

            All calls to jemalloc will be redirected in this mode to the libc malloc.

        Otherwise, this will include the necessary headers to access the jemalloc library as we have defined it.

**********************************************************************************/

#ifndef _EAGLE_JEMALLOC_OR_SLOW_H
#define _EAGLE_JEMALLOC_OR_SLOW_H


#ifdef ALLOC_SLOW
  #include <stdlib.h>

  #define je_malloc      malloc
  #define je_free        free
  #define je_calloc      calloc
  #define je_realloc     realloc
#else
  #include <jemalloc/jemalloc.h>
#endif

#endif
// vim: set ts=4 st=4 sw=4 expandtab :
