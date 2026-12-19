#pragma once

namespace ps2 {

bool request_state_operation(bool loading, const char *path, void (*complete)(bool loading, bool success));

}
