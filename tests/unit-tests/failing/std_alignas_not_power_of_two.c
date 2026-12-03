/* C23 6.7.6p4 (constraint): the alignment shall be a valid alignment (a power of two) */
alignas(3) int x; // Error: invalid alignment 3
