/////////////////////////////////////////////////////////////////////////////
//                                                                         //
//             LOBACHEVSKY STATE UNIVERSITY OF NIZHNY NOVGOROD             //
//                                                                         //
//                       Copyright (c) 2021 by UNN.                        //
//                          All Rights Reserved.                           //
//                                                                         //
//  File:      MPICalculationAsync.cpp                                     //
//                                                                         //
//  Purpose:   Source file for Async MPI calculation class                 //
//                                                                         //
//  Author(s): Lebedev I.                                                  //
//                                                                         //
/////////////////////////////////////////////////////////////////////////////

#include "MPICalculationAsync.h"

#include <stdlib.h>
#include <string.h>
#include <cstring>
#include <vector>

#include "TaskFactory.h"
#include "TrialFactory.h"

#include <cmath>
#include <float.h>

// ------------------------------------------------------------------------------------------------
// Индекс испытания по значениям функций, присланным рабочим процессом - как в
// OMPCalculation::StartCalculate: первое нарушенное ограничение (значение > 0) или последняя
// функция; не конечное значение - точка невычислима (-2); значение не меньше 1.7e308 - тоже
// (-3): Task::CalculateFuncs возвращает MaxDouble, если вычисление функции бросило исключение
// (например, разошёлся расчёт задачи на Python). Без этой проверки такое значение шло в метод
// как обычное, и Method::CalculateGlobalR падал с «Infinite R!» (MPI_Abort всего решения).
static int MpiTrialIndex(const double* funcValues, int numOfFunc)
{
  for (int fNumber = 0; fNumber < numOfFunc; fNumber++)
  {
#ifdef WIN32
    if (!_finite(funcValues[fNumber]))
#else
    if (!std::isfinite(funcValues[fNumber]))
#endif
      return -2;
    if ((fNumber == numOfFunc - 1) || (funcValues[fNumber] > 0))
      return funcValues[fNumber] >= 1.7e308 ? -3 : fNumber;
  }
  return -1;
}

// ------------------------------------------------------------------------------------------------

int MPICalculationAsync::transferPointSize = 0;
int MPICalculationAsync::inFlight = 0;
std::vector<Trial*> MPICalculationAsync::pending;
int MPICalculationAsync::numOfFunc = 1;


void MPICalculationAsync::SetPending(int child, Trial* trial)
{
    if (child < 0)
        return;
    if ((int)pending.size() <= child)
        pending.resize(child + 1, nullptr);
    pending[child] = trial;
}


std::vector<Trial*> MPICalculationAsync::PendingTrials()
{
    std::vector<Trial*> result;
    for (Trial* t : pending)
        if (t != nullptr)
            result.push_back(t);
    return result;
}


void MPICalculationAsync::SendPoint(Trial* trial, int child)
{
    // Точка задачи (у подзадачи HDSolver - полная точка, у обычной задачи - y)
    transferPointSize = pTask->GetTransferPointSize();
    numOfFunc = pTask->GetNumOfFunc();
    std::vector<double> point(transferPointSize);
    pTask->TransformPoint(point.data(), trial->y);
    MPI_Send(point.data(), transferPointSize, MPI_DOUBLE, child, TagChildSolved, MPI_COMM_WORLD);
    inFlight++;
    SetPending(child, trial);
}


bool MPICalculationAsync::CalculateAll(InformationForCalculation& inputSet, TResultForCalculation& outputSet)
{
    const int workers = parameters.GetProcNum() - 1;
    if (workers < 1)
        return false;
    // Результаты прежних асинхронных заданий не должны попасть к этим испытаниям
    AsyncFinilize();

    const size_t n = inputSet.trials.size();
    outputSet.trials.assign(inputSet.trials.begin(), inputSet.trials.end());
    outputSet.countCalcTrials.assign(pTask->GetNumOfFunc(), 0);

    MPI_Status status;
    for (size_t start = 0; start < n; start += workers)
    {
        const size_t end = (n < start + workers) ? n : start + workers;
        for (size_t i = start; i < end; i++)
        {
            int isFinish = 0;
            const int child = (int)(i - start) + 1;
            MPI_Send(&isFinish, 1, MPI_INT, child, TagChildSolved, MPI_COMM_WORLD);
            SendPoint(inputSet.trials[i], child);
        }
        std::vector<double> point(transferPointSize);
        for (size_t i = start; i < end; i++)
        {
            const int child = (int)(i - start) + 1;
            Trial* trial = inputSet.trials[i];
            MPI_Recv(&trial->index, 1, MPI_INT, child, TagChildSolved, MPI_COMM_WORLD, &status);
            MPI_Recv(point.data(), (int)point.size(), MPI_DOUBLE, child, TagChildSolved, MPI_COMM_WORLD, &status);
            MPI_Recv(trial->FuncValues, MaxNumOfFunc, MPI_DOUBLE, child, TagChildSolved, MPI_COMM_WORLD, &status);
            inFlight--;
            SetPending(child, nullptr);
            // Итоговый индекс - как в RecieveCalculatedFunctional
            trial->index = MpiTrialIndex(trial->FuncValues, pTask->GetNumOfFunc());
            for (int j = 0; j <= trial->index; j++)
                outputSet.countCalcTrials[j]++;
        }
    }
    return true;
}


std::vector<Trial*> MPICalculationAsync::AsyncFinilize(bool keep)
{
    // Необходимо собрать данные со всех процессов, кроме того, который
    // последним прислал ответ, так как он уже свободен.
    MPI_Status status;
    Trial OptimEstimation;
    int Child;
    std::vector<Trial*> done;

    if (parameters.DebugAsyncCalculation != 0) {
        std::ofstream fout;
        fout.open("../_build/async.txt");
        fout << parameters.GetProcNum() << "\n";
        fout << parameters.GetProcNum();
        fout.close();
    }

    // Результаты всех заданий в работе (прежде - всегда GetProcNum() - 2: решение, остановленное
    // внутри итерации, оставляло задания у рабочих процессов, и их результаты следующее решение
    // того же процесса (блок HDSolver) принимало как свои). Без заданий - ничего не делает.
    std::vector<double> point(transferPointSize > 0 ? transferPointSize : (int)parameters.Dimension);
    // keep: результат - в само испытание (прежде - во временное, и результаты последних заданий
    // решения терялись: в файле испытаний они оставались без значений, а лучшее из них не
    // попадало в оценку оптимума)
    for (; inFlight > 0; inFlight--) {
        MPI_Recv(&OptimEstimation.index, 1, MPI_INT, MPI_ANY_SOURCE, TagChildSolved, MPI_COMM_WORLD, &status);
        Child = status.MPI_SOURCE;
        Trial* trial = (keep && Child >= 0 && Child < (int)pending.size()) ? pending[Child] : nullptr;
        Trial* target = trial != nullptr ? trial : &OptimEstimation;
        MPI_Recv(point.data(), (int)point.size(), MPI_DOUBLE, Child, TagChildSolved, MPI_COMM_WORLD, &status);
        MPI_Recv(target->FuncValues, MaxNumOfFunc, MPI_DOUBLE, Child, TagChildSolved, MPI_COMM_WORLD, &status);
        SetPending(Child, nullptr);
        if (trial != nullptr) {
            trial->index = MpiTrialIndex(trial->FuncValues, numOfFunc);
            done.push_back(trial);
        }
    }
    pending.assign(pending.size(), nullptr);
    return done;
}

// ------------------------------------------------------------------------------------------------

void MPICalculationAsync::RecieveCalculatedFunctional()
{
    MPI_Status status;
    int index;
    int i;

    // Принимаем индекс точки
    MPI_Recv(&index, 1, MPI_INT, MPI_ANY_SOURCE, TagChildSolved, MPI_COMM_WORLD, &status);
    ChildNumRecv = status.MPI_SOURCE; // MPI-ранг ответившего процесса

    // Запоминаем внутренний индекс процесса
    ChildNum = ChildNumRecv - 1;
    vecTrials[ChildNum]->index = index;
    // Принимаем координаты точки (рабочий процесс возвращает полученную точку задачи - её координаты
    // не нужны: y испытания остаётся как есть; у подзадачи HDSolver это точка другой размерности)
    std::vector<double> point(transferPointSize > 0 ? transferPointSize : (int)parameters.Dimension);
    MPI_Recv(point.data(), (int)point.size(), MPI_DOUBLE, ChildNumRecv, TagChildSolved, MPI_COMM_WORLD, &status);
    // Принимаем значения функционалов
    MPI_Recv(vecTrials[ChildNum]->FuncValues, MaxNumOfFunc, MPI_DOUBLE, ChildNumRecv, TagChildSolved, MPI_COMM_WORLD, &status);
    inFlight--;
    SetPending(ChildNumRecv, nullptr);

    // Определяем итоговый индекс
    vecTrials[ChildNum]->index = MpiTrialIndex(vecTrials[ChildNum]->FuncValues, pTask->GetNumOfFunc());
}

// ------------------------------------------------------------------------------------------------

void MPICalculationAsync::FirstStartCalculate(InformationForCalculation& inputSet,
    TResultForCalculation& outputSet)
{
    isFirst = false;

    vecTrials.reserve(parameters.GetProcNum() - 1);

    for (unsigned int i = 0; i < parameters.NumPoints; i++)
    {
        int isFinish = 0;
        // Отправляем флаг, что есть работа
        MPI_Send(&isFinish, 1, MPI_INT, i + 1, TagChildSolved, MPI_COMM_WORLD);

        vecTrials.push_back(inputSet.trials[i]);
        Trial* trail = inputSet.trials[i];
        trail->index = 0;
        vecTrials[i]->index = 0;
        // Отправляем координаты точки задачи
        SendPoint(trail, i + 1);
    }

    RecieveCalculatedFunctional();

    outputSet.trials[ChildNum] = vecTrials[ChildNum];
    for (int j = 0; j <= outputSet.trials[ChildNum]->index; j++)
        outputSet.countCalcTrials[j]++;
    vecTrials[ChildNum] = 0;
}


// ------------------------------------------------------------------------------------------------

void MPICalculationAsync::StartCalculate(InformationForCalculation& inputSet,
    TResultForCalculation& outputSet)
{
    int isFinish = 0;
    if (ChildNumRecv < 1 || ChildNumRecv >= parameters.GetProcNum()) {
        std::cout << "Error with CHILDNUMRECV!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!\n";
    }
    if (ChildNum < 0 || ChildNum >= vecTrials.size()) {
        std::cout << "Error with CHILDNUM!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!\n";
    }
    if (vecTrials[ChildNum] != 0 || inputSet.trials[0] == 0) {
        std::cout << "Error with trial!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!\n";
    }

    MPI_Send(&isFinish, 1, MPI_INT, ChildNumRecv, TagChildSolved, MPI_COMM_WORLD);

    vecTrials[ChildNum] = inputSet.trials[0];

    SendPoint(vecTrials[ChildNum], ChildNumRecv);

    RecieveCalculatedFunctional();

    outputSet.trials[0] = vecTrials[ChildNum];
    for (int j = 0; j <= outputSet.trials[0]->index; j++)
        outputSet.countCalcTrials[j]++;
    vecTrials[ChildNum] = 0;
}


// ------------------------------------------------------------------------------------------------

void MPICalculationAsync::Calculate(InformationForCalculation& inputSet,
    TResultForCalculation& outputSet)
{
    if (inputSet.trials.size() > 0)
    {
        outputSet.trials.clear();
        outputSet.trials.resize(inputSet.trials.size());
        for (unsigned i = 0; i < outputSet.trials.size(); i++)
            outputSet.trials[i] = 0;


        outputSet.countCalcTrials.clear();
        outputSet.countCalcTrials.resize(pTask->GetNumOfFunc());
        for (int i = 0; i < pTask->GetNumOfFunc(); i++)
            outputSet.countCalcTrials[i] = 0;

    }
    if (isStartComputingAway)
    {
        if (isFirst) {
            if (parameters.DebugAsyncCalculation != 0) {
                std::ofstream fout;
                fout.open("../_build/async.txt");
                fout << parameters.GetProcNum() << "\n";
                fout << 1;
                fout.close();
            }
            FirstStartCalculate(inputSet, outputSet);
        }
        else {
            StartCalculate(inputSet, outputSet);
        }
    }
    else
    {
        if (countCalculation > 0)
        {
            countCalculation--;

            for (unsigned i = 0; i < outputSet.trials.size(); i++)
            {
                inputCalculation.trials.push_back(inputSet.trials[i]);
            }

            if (countCalculation > 0)
                firstCalculation->ContinueComputing();

            for (unsigned int i = 0; i < inputSet.trials.size(); i++)
            {
                for (int j = 0; j <= outputSet.trials[i]->index; j++)
                    outputSet.countCalcTrials[j]++;
            }
        }

        if (countCalculation == 0)
        {
            countCalculation--;
            isStartComputingAway = true;

            for (unsigned i = 0; i < resultCalculation.trials.size(); i++)
                resultCalculation.trials[i] = inputCalculation.trials[i];

            if (isFirst)
                FirstStartCalculate(inputCalculation, resultCalculation);
            else
                StartCalculate(inputCalculation, resultCalculation);
        }
    }

    if (parameters.DebugAsyncCalculation != 0) {
        std::ifstream fin("../_build/async.txt");
        int i;
        fin >> i;
        fin >> i;
        fin.close();

        i++;
        if (i == parameters.GetProcNum()) {
            i = 1;
        }

        std::ofstream fout;
        fout.open("../_build/async.txt");
        fout << parameters.GetProcNum() << "\n";
        fout << i;
        fout.close();
    }
}