#pragma once
// Request the AP dedup table be flushed on wifi_enum's own task (honoured within ~250 ms).
void wifi_enum_request_clear(void);
