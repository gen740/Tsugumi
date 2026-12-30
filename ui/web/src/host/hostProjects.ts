import { L } from '../i18n'
import { FailureCode } from '../../shared/gen/tsugumi/service/failure-code'

// Presentation only: the host core decides which failure applies.
export function hostProjectErrorText(code: FailureCode, message?: string): string {
  switch (code) {
    case FailureCode.busy: return message ?? L('プロジェクトの操作に失敗しました。')

    case FailureCode.invalid_project_name: return L('フォルダ名に使えない文字が含まれているか、名前が空です。')
    case FailureCode.folder_not_empty: return L('作成先は空ではありません。空のフォルダか新しい名前を選んでください。')
    case FailureCode.project_too_large: return L('プロジェクトが大きすぎます（64 MB まで）。')
    case FailureCode.invalid_project: return L('有効なプロジェクトのフォルダを指定してください。複製先は元のフォルダの外にしてください。')
    case FailureCode.demo_not_found: return L('デモが見つかりません。')
    case FailureCode.invalid_language: return L('デモの言語が正しくありません。')
    case FailureCode.permission_denied: return L('この操作にはユーザーの権限が必要です。')
    default: return message || L('プロジェクトの操作に失敗しました。')
  }
}
