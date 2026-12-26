/* SPDX-License-Identifier: MIT */
#include <X11/SM/SMlib.h>
#include <stdio.h>
#include <stdlib.h>

int main(void)
{
    SmcCallbacks callbacks = {0};
    char *id = NULL;
    char error[256] = {0};
    SmcConn connection = SmcOpenConnection(NULL, NULL, SmProtoMajor, SmProtoMinor, 0, &callbacks, NULL, &id,
                                           sizeof(error), error);
    if (!connection) {
        fprintf(stderr, "%s\n", error);
        return 1;
    }
    SmcCloseConnection(connection, 0, NULL);
    const int status = id && *id ? 0 : 1;
    free(id);
    return status;
}
