# AIXDecisionCloudFeatureAction.doAction · INCOMPLETE

第 7267 条记录。以下为人工整理的部分源码。局部名称按用途命名，模块绑定 logTag 对应字符串 “AIXDecisionCloudFeatureAction”。⟦INCOMPLETE⟧ 标记指出尚未确定的控制流，整段仅供阅读。

在拦截钩子未接管时，方法检查动作参数，读取请求中的 `totalList` 与 `updateList`，把用户和设备标识连同特征列表传给云特征 RPC。响应失败时以 `false` 完成 Promise。响应成功但特征列表为空或类型不符时以 `true` 完成，跳过保存。

响应特征少于请求项时，方法尝试用请求项的非空字符串默认值补齐缺项。随后处理 `cf_device_score` 并匹配更新项的 `seqId`。只有存在替换项时才合并保留项与替换项。如果走到保存步骤且没有替换项，传给保存方法的是空数组。普通解析、转换或保存异常进入文末标注的 `catch`。

~~~js
doAction(actionInput) {
  let hookResult;
  let newTarget = new.target;
  let receiver = this;
  let action = actionInput;
  if (_qf_6fe4e == null || !(hookResult = _qf_6fe4e.r("doAction", receiver, action))["invoked"]) {
    return new Promise((resolvePromise, rejectPromise) => {
      let resultRecord;
      let totalList;
      let updateList;
      let operation;
      let resolve = resolvePromise;
      if (_qf_6fe4e == null || !_qf_6fe4e.r("doAction0", null, resolve, rejectPromise)["invoked"]) {
        if (!super.canDoAction(action)) {
          resolve(false);
          return;
        }
        totalList = (resultRecord = AIXRecordUtils.convertMap2Record(action.results))["totalList"];
        updateList = resultRecord["updateList"];
        if (!(totalList instanceof Array) || totalList instanceof Array && totalList.length == 0 || updateList !== (void 0) && !(updateList instanceof Array)) {
          AIXLogger.error(logTag, "protocol mismatch");
          resolve(false);
          return;
        }
        const uid = AntUserContext.userId() != (void 0) ? AntUserContext.userId() : "";
        const apdid = DeviceInfo.getInstance().getApDid();
        const utdid = DeviceInfo.getInstance().getDeviceId();
        const requestArgs = [
          {input: {uid: uid, apdid: apdid, utdid: utdid}, featureBaseInfos: totalList}
        ];
        const rpcService = RpcServiceFactory.getSimpleRpcService();
        operation = "com.alipay.mobileufs.cloudfeature.queryCloudFeature";
        const callbacks = {onSuccess(response) {
          let encodedScore;
          let zero;
          let feature;
          let update;
          let requested;
          let returned;
          let replacedNames;
          let mapsToSave;
          let callbackNewTarget = new.target;
          let callbackReceiver = this;
          if (_qf_6fe4e == null || !_qf_6fe4e.r("onSuccess", null, response)["invoked"]) {
            if (!response.success) {
              resolve(false);
            } else {
              try {
                const features = JSON.parse(response.responseBodyStr)["cloudFeatureQueryInfos"];
                if (!(features instanceof Array) || (zero = 0, features.length == 0)) {
                  resolve(true);
                  return;
                }
                if (features.length < totalList.length) {
                  const returnedKeys = [];
                  for (returned of features) {
                    const responseName = returned["featureName"] != (void 0) ? returned["featureName"] : "";
                    const responseDomain = returned["l1DomainCode"] != (void 0) ? returned["l1DomainCode"] : "";
                    returnedKeys.push(responseName + responseDomain);
                  }
                  for (requested of totalList) {
                    const defaultValue = requested["defaultReturnValue"];
                    if (typeof defaultValue !== "string") {
                      continue;
                    }
                    if (defaultValue.length == zero) {
                      continue;
                    }
                    const requestedName = requested["featureName"] != (void 0) ? requested["featureName"] : "";
                    const requestedDomain = requested["l1DomainCode"] != (void 0) ? requested["l1DomainCode"] : "";
                    const requestedKey = requestedName + requestedDomain;
                    if (!returnedKeys.includes(requestedKey)) {
                      const defaultFeature = {featureName: requestedName, l1DomainCode: requestedDomain, featureValue: defaultValue, timestamp: Date.now()};
                      features.push(defaultFeature);
                    }
                  }
                }
                const originalsToReplace = [];
                const replacements = [];
                for (feature of features) {
                  let scoreCopy;
                  try {
                    const name = feature["featureName"] != (void 0) ? feature["featureName"] : "";
                    const domain = feature["l1DomainCode"] != (void 0) ? feature["l1DomainCode"] : "";
                    let replacement = {};
                    if (name == "cf_device_score") {
                      scoreCopy = {};
                      Object.entries(feature).forEach((entry) => {
                        if (_qf_6fe4e == null || !_qf_6fe4e.r("onSuccess0", null, entry)["invoked"]) {
                          const copyTarget = scoreCopy;
                          const propertyKey = entry[0];
                          const propertyValue = entry[1];
                          copyTarget[propertyKey] = propertyValue;
                          return;
                        }
                      });
                      replacement = scoreCopy;
                      scoreCopy["highSpeedStore"] = 1;
                      const scoreValue = feature["featureValue"];
                      if (!(typeof scoreValue == "string" || typeof scoreValue == "number") || !(scoreValue > zero)) {
                        const fallbackScore = {score: 78, type: -2};
                        encodedScore = JSON.stringify(fallbackScore);
                      } else {
                        const positiveScore = {score: scoreValue, type: 1};
                        encodedScore = JSON.stringify(positiveScore);
                      }
                      replacement["featureValue"] = encodedScore;
                      originalsToReplace.push(feature);
                      replacements.push(replacement);
                    }
                    for (update of updateList) {
                      let updateCopy;
                      const seqId = update["seqId"] != (void 0) ? update["seqId"] : "";
                      if (seqId.length == zero) {
                        continue;
                      }
                      const updateName = update["featureName"] != (void 0) ? update["featureName"] : "";
                      const updateDomain = update["l1DomainCode"] != (void 0) ? update["l1DomainCode"] : "";
                      if (name != updateName || domain != updateDomain) {
                        continue;
                      }
                      if (!(Object.entries(replacement).length == zero)) {
                        replacement["seqId"] = seqId;
                      } else {
                        updateCopy = {};
                        Object.entries(feature).forEach((entry) => {
                          if (_qf_6fe4e == null || !_qf_6fe4e.r("onSuccess1", null, entry)["invoked"]) {
                            const copyTarget = updateCopy;
                            const propertyKey = entry[0];
                            const propertyValue = entry[1];
                            copyTarget[propertyKey] = propertyValue;
                            return;
                          }
                        });
                        const withSequence = updateCopy;
                        updateCopy["seqId"] = seqId;
                        replacements.push(withSequence);
                        originalsToReplace.push(feature);
                      }
                      break;
                    }
                  } catch (itemError) {
                    throw itemError;
                  }
                }
                let featuresToSave = [];
                if (originalsToReplace.length > zero) {
                  replacedNames = [];
                  originalsToReplace.forEach((feature) => {
                    if (_qf_6fe4e == null || !_qf_6fe4e.r("onSuccess2", null, feature)["invoked"]) {
                      const featureName = feature["featureName"];
                      replacedNames.push(featureName);
                      return;
                    }
                  });
                  featuresToSave = [...features.filter((feature) => {
                    let hookResult;
                    if (_qf_6fe4e == null || !(hookResult = _qf_6fe4e.r("onSuccess3", null, feature))["invoked"]) {
                      const featureName = feature["featureName"];
                      return !replacedNames.includes(featureName);
                    }
                    return hookResult["result"];
                  }), ...replacements];
                }
                mapsToSave = [];
                featuresToSave.forEach((feature) => {
                  if (_qf_6fe4e == null || !_qf_6fe4e.r("onSuccess4", null, feature)["invoked"]) {
                    mapsToSave.push(AIXRecordUtils.convertRecord2Map(feature));
                    return;
                  }
                });
                AIXCloudFeatureManager.sharedInstance.saveCloudFeatureDataArray(mapsToSave);
                resolve(true);
              } catch (responseError) {
                ⟦INCOMPLETE：PC 8692 或 8743 关闭迭代器失败后的处理语义待定。⟧
                // 以下两行适用于词法环境链完整的异常来路。
                AIXLogger.error(logTag, "op: " + operation + ", rpc response body: " + response.responseBodyStr + " invaild..");
                resolve(false);
              }
            }
            return;
          }
        }, onError(failure) {
          if (_qf_6fe4e == null || !_qf_6fe4e.r("onError", null, failure)["invoked"]) {
            AIXLogger.error(logTag, "rpcException op: " + operation + ", error: " + failure.rpcException.mErrorCode + " errMsg: " + failure.rpcException.mErrorMsg + "");
            resolve(false);
            return;
          }
        }};
        rpcService.executeRPCJson(operation, new Map(), requestArgs, callbacks);
        return;
      }
    });
  }
  return hookResult["result"];
}
~~~
