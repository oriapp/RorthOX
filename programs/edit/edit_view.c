#include "edit_view.h"

int edit_view_changed_rows(const char *shown, const char *next, int rows, int columns, int last_row_cells,
                           unsigned char *changed)
{
    int count = 0;
    for (int row = 0; row < rows; row++)
    {
        int start = row * columns;
        int cells = row == rows - 1 ? last_row_cells : columns;
        changed[row] = 0;
        for (int i = start; i < start + cells; i++)
        {
            if (shown[i] != next[i])
            {
                changed[row] = 1;
                count++;
                break;
            }
        }
    }
    return count;
}
