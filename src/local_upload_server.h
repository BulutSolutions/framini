#pragma once

// Owner-task-only lifecycle. These functions touch network clients and must be
// called exclusively by the session owner while the radio is ready.
bool local_upload_server_begin();
void local_upload_server_stop();
void local_upload_server_handle_client();
