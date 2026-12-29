import { Ref } from 'react';
export interface Toolbar {
    assetType: SGDBAssetType;
    onSizeChange: (size: any) => void;
    onFilterClick: () => void;
    onOfficialAssetsClick: () => void;
    onLogoPosClick: () => void;
    disabled: boolean;
    noFocusRing?: boolean;
    ref?: Ref<ToolbarRefType>;
}
export type ToolbarRefType = {
    focus: () => void;
    assetSizeStyleAttr: any;
};
declare const Toolbar: ({ assetType, onSizeChange, onFilterClick, onOfficialAssetsClick, onLogoPosClick, disabled, noFocusRing, ref, }: Toolbar) => JSX.Element | null;
export default Toolbar;
