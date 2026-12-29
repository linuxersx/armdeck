import { IAppOverview } from '@decky/ui';
declare const getAppOverview: (appId: number) => Promise<IAppOverview | null>;
export default getAppOverview;
