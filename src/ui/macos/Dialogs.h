#pragma once
// Hộp thoại dùng chung (NSAlert). Confirm / ShowError / Prompt chạy modal (app-modal, gọn cho luồng lệnh);
// AskConflict là sheet gắn vào cửa sổ (không chặn các cửa sổ khác trong lúc job chờ).
#import <AppKit/AppKit.h>

#include <functional>

#include "JobQueue.h"

bool      EPConfirm(NSWindow* window, NSString* title, NSString* text, NSString* okText, bool destructive = false);
void      EPShowError(NSWindow* window, NSString* title, NSString* text);
// nil: huỷ hoặc để trống.
NSString* EPPrompt(NSWindow* window, NSString* title, NSString* label, NSString* initial, NSString* okText);

// Xung đột / lỗi của một job (JobQueue::ConflictHandler). done chạy trên main thread đúng một lần.
void EPAskConflict(NSWindow* window, const ConflictRequest& request, JobType type,
                   std::function<void(ConflictDecision)> done);
