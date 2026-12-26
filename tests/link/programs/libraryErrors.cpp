#include "library.h"

LibraryError::~LibraryError() = default;

int libraryThrows(int code)
{
    LibraryError error;
    error.code = code;
    throw error;
}

int libraryCatches(void (*function)())
{
    try
    {
        function();
    }
    catch (const LibraryError& error)
    {
        return error.code;
    }
    catch (...)
    {
        return -1;
    }
    return 0;
}
