/*
--------------------------------------------------------------------------------
This library is free software; you can redistribute it and/or
modify it under the terms of the GNU Library General Public
License as published by the Free Software Foundation; either
version 2 of the License, or (at your option) any later version.
This library is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
Library General Public License for more details.
You should have received a copy of the GNU Library General Public
License along with this library; if not, write to the
Free Software Foundation, Inc., 51 Franklin St, Fifth Floor,
Boston, MA  02110-1301, USA.
--------------------------------------------------------------------------------
*/

// Copyright (c) 2022 John Seamons, ZL4VO/KF6VO

#pragma once

typedef enum { NAT_NO_DELETE,
               NAT_DELETE } nat_delete_e;
void UPnP_port(nat_delete_e nat_delete);

typedef enum { WAKEUP_REG,
               WAKEUP_REG_STATUS } wakeup_reg_e;
bool wakeup_reg_kiwisdr_com(wakeup_reg_e wakeup_reg);

#define FILE_DOWNLOAD_RELOAD       0
#define FILE_DOWNLOAD_DIFF_RESTART 1

void file_GET(void* param);

kstr_t* curl_get(const char* url, long timeout_s, int *status);
// http_status, when asked for, is the status line the answer came with. It is
// not the same question as *status ("did the transfer happen"): an error page
// transfers perfectly well, and a caller that reads the body of an error has to
// be able to tell a refusal from an answer.
kstr_t* curl_get_reply(const char* url, long timeout_s, int *status, int *http_status = NULL);
int curl_get_file(const char* url, const char* filename, long timeout_s);
int curl_get_file_resume(const char* url, const char* filename, long timeout_s);
