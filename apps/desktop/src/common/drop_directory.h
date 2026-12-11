/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-03
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DROP_DIRECTORY_H_
#define _DROP_DIRECTORY_H_

#include <filesystem>
#include <vector>

namespace crossdesk {

// Coordinates are in the same global screen space as the captured display bounds.
// An empty path means the target could not be identified as a filesystem folder.
std::filesystem::path DropDirectoryAtPoint(int x, int y);

// A source must be a filesystem item under the press, never the view background.
std::vector<std::filesystem::path> DragFilesAtPoint(int x, int y);

bool SupportsFolderHitTesting();

}  // namespace crossdesk

#endif
