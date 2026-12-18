// Owned Dev Desktop task ordering module (tested by tests/desktop_model.test.mjs).
// Baseline stable desktop keeps default task order and hides the optional confirmation-priority
// sort entry until the user authorizes a candidate desktop modification.

export interface SortableTaskItem {
  task_id: string
  status: string
  needs_human: boolean
  waiting_reason: string
  updated_at?: number
}

export const DESKTOP_RELEASE_TAG: string = 'stable-v1.0.0'

// When enabled by an authorized desktop self-modification, Home.ets renders the on-demand
// confirmation-priority sort toggle ('btn_confirm_sort_tasks') in the active tasks header.
export const CONFIRM_SORT_ENTRY_ENABLED: boolean = false
export const CONFIRM_SORT_BUTTON_LABEL: string = '按需确认排序'
export const CONFIRM_SORT_ACTIVE_LABEL: string = '已按确认置顶'
export const CONFIRM_SORT_BADGE_TEXT: string = '待确认优先'

export function isTaskPendingConfirmation(item: SortableTaskItem): boolean {
  return item.needs_human || item.status === 'waiting_human' || item.waiting_reason.length > 0
}

export function sortTasksForDesktop<T extends SortableTaskItem>(tasks: T[], sortMode: string): T[] {
  const copy: T[] = tasks.slice()
  if (sortMode === 'confirm_first' && CONFIRM_SORT_ENTRY_ENABLED) {
    // Baseline placeholder before AI self-modification activates priority sorting.
    return copy
  }
  return copy
}
