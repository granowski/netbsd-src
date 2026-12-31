### File: sys/fs/apfs/apfs_unicode.h

#### Overview
`apfs_unicode.h` is a dedicated header file for managing and transforming Unicode data within the APFS framework. It defines the necessary constants for Unicode normalization and folding, and declares the primary function responsible for performing these transformations.

#### Key Definitions
*   **Unicode Constants**:
    *   `APFS_UNICODE_NFD`: Defines the Normal Form Decomposition mode, used to break down complex characters into a sequence of simpler code points for consistent handling.
    *   `APFS_UNICODE_CASEFOLD`: Defines the Case Folding mode, used for comparison that ignores case differences (e.g., treating 'A' and 'a' as identical).
*   **Function Declaration**:
    *   `apfs_unicode_transform(const char *input, size_t len, unsigned int transform_flag, uint32_t **outp, size_t *outlen)`: This function is the core API for Unicode processing.
        *   It accepts input string data, its length, and a flag (`transform_flag`) determining the required transformation (NFD, CaseFold, etc.).
        *   It returns the resulting transformed Unicode sequence via `*outp` and the resulting length via `*outlen`.
        *   **Memory Management**: The documentation specifies that the caller is responsible for freeing the memory allocated for the transformed output using `kmem_free(outp, outlen * sizeof(*outp))`.

#### Usage Notes
This header ensures that the APFS can correctly handle the complexities of international text data by providing standardized tools for normalization and case-insensitive comparisons. Any module dealing with strings in APFS must include this header and correctly manage the memory returned by `apfs_unicode_transform`.