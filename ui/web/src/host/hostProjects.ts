import { L } from '../i18n'
import { FailureCode } from '../../shared/gen/tsugumi/service/failure-code'

// Presentation only: the host core decides which failure applies.
export function hostProjectErrorText(code: FailureCode, message?: string): string {
  switch (code) {
    case FailureCode.chatgpt_sign_in_required:
    case FailureCode.chatgpt_plan_disabled:
    case FailureCode.busy: return message ?? L('プロジェクトの操作に失敗しました。')
    case FailureCode.chatgpt_account_changed: return L('使用中の ChatGPT アカウントが変わりました。セットアップを完了するには、もう一度サインインしてください。')
    case FailureCode.conversation_identity_mismatch: return L('このプロジェクトの会話記録は別のプロジェクト ID に属しています。バックアップから対応する .tsugumi フォルダを復元してください。新しい会話を始める場合は、プロジェクトを閉じ、sessions フォルダを .tsugumi の外に移動して保管してから開き直してください。会話の記録は削除していません。')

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
